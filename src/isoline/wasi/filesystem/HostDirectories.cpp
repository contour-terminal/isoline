// SPDX-License-Identifier: Apache-2.0
// wasi:filesystem's read-directory (P14a Task 15, D7): a stream of directory entries the guest reads, over a
// coroutine on the event loop that opens the directory's stream on the guest's first ask and reads at most
// maxDirectoryEntriesPerRead entries per ask. It holds shares of the descriptor and of the directory stream,
// so the guest may drop the descriptor while it lists.
#include <algorithm>
#include <deque>
#include <iterator>
#include <mutex>
#include <new>
#include <optional>
#include <utility>
#include <vector>

#include <isoline/wasi/HostFailures.hpp>
#include <isoline/wasi/filesystem/HostDescriptor.hpp>

namespace isoline::wasi::filesystem
{

namespace pump = ::isoline::wasi::detail;

namespace
{
    /// What the guest's directory stream shares with its coroutine.
    struct DirectoryState
    {
        /// @param loop The loop the coroutine runs on, the demand queue's executor.
        explicit DirectoryState(core::net::EventLoop& loop):
            demand { loop, core::async::AsyncQueueOptions { .capacity = 1 } }
        {
        }

        std::mutex mutex;                                 ///< Guards everything below but the queue.
        std::deque<types::DirectoryEntry> ready;          ///< Read, not yet taken by the guest.
        pump::PumpPhase phase = pump::PumpPhase::Running; ///< Where the listing is.
        std::optional<ErrorCode> error;                   ///< Why it failed.
        std::optional<component::api::Waker> streamWaker; ///< The guest's read waiting for entries.
        std::optional<component::api::Waker> futureWaker; ///< The guest's read of the future.
        pump::SourceRead read = pump::SourceRead::Idle;   ///< Whether a batch is wanted or read.
        core::async::AsyncQueue<uint8_t> demand;          ///< A batch is wanted; closed when abandoned.
    };

    /// The guest's directory stream.
    class DirectoryProducer final: public component::api::IStreamProducer<types::DirectoryEntry>
    {
      public:
        DirectoryProducer(std::shared_ptr<DirectoryState> state, uint32_t maxPerWrite) noexcept:
            _state { std::move(state) }, _maxPerWrite { std::max<uint32_t>(maxPerWrite, 1) }
        {
        }
        DirectoryProducer(DirectoryProducer const&) = delete;
        DirectoryProducer& operator=(DirectoryProducer const&) = delete;
        DirectoryProducer(DirectoryProducer&&) = delete;
        DirectoryProducer& operator=(DirectoryProducer&&) = delete;

        /// The guest dropped the stream (or the store ended): the coroutine stops.
        ~DirectoryProducer() override
        {
            auto const lock = std::scoped_lock { _state->mutex };
            if (_state->phase == pump::PumpPhase::Running)
                _state->phase = pump::PumpPhase::Abandoned;
            _state->streamWaker.reset();
            _state->demand.close();
            if (auto const& waker = _state->futureWaker)
                waker->wake();
        }

        [[nodiscard]] std::expected<component::api::Progress, isoline::runtime::HostFailure> produce(
            component::api::HostComponentContext& /*context*/,
            component::api::Destination<types::DirectoryEntry>& destination,
            component::api::Finish finish,
            component::api::Waker const& waker) noexcept override
        {
            auto const lock = std::scoped_lock { _state->mutex };
            if (finish == component::api::Finish::Yes)
            {
                _state->streamWaker.reset();
                return component::api::Progress::Cancelled;
            }
            if (!_state->ready.empty())
            {
                if (destination.remaining() == 0)
                    return component::api::Progress::Completed;
                // At most maxDirectoryEntriesPerRead per write, whatever the guest posted.
                auto const count =
                    std::min<std::size_t>({ _state->ready.size(), destination.remaining(), _maxPerWrite });
                try
                {
                    auto const batch = std::vector<types::DirectoryEntry>(
                        _state->ready.begin(),
                        std::next(_state->ready.begin(), static_cast<std::ptrdiff_t>(count)));
                    auto const written =
                        destination.write(std::span<types::DirectoryEntry const> { batch }).value_or(0);
                    _state->ready.erase(
                        _state->ready.begin(),
                        std::next(_state->ready.begin(), static_cast<std::ptrdiff_t>(written)));
                }
                catch (std::bad_alloc const&)
                {
                    return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
                }
                return component::api::Progress::Completed;
            }
            if (_state->phase != pump::PumpPhase::Running)
                return component::api::Progress::Dropped;
            _state->streamWaker = waker;
            if (_state->read == pump::SourceRead::Idle)
            {
                _state->read = pump::SourceRead::Wanted;
                std::ignore = _state->demand.push(uint8_t { 1 });
            }
            return component::api::Progress::Pending;
        }

      private:
        std::shared_ptr<DirectoryState> _state;
        uint32_t _maxPerWrite;
    };

    /// Ends the listing of @p state with @p phase (and @p error), waking both readers. Its mutex is held.
    void endListing(DirectoryState& state, pump::PumpPhase phase, std::optional<ErrorCode> error)
    {
        if (state.phase == pump::PumpPhase::Running)
        {
            state.phase = phase;
            state.error = std::move(error);
        }
        if (auto const& waker = state.streamWaker)
            waker->wake();
        if (auto const& waker = state.futureWaker)
            waker->wake();
    }

    /// The coroutine of a listing: opens @p descriptor's directory stream on the first ask, then reads at
    /// most
    /// @p maxPerAsk entries per ask until the end, an error, or the guest drops the stream.
    [[nodiscard]] core::async::Task<void> runListing(std::shared_ptr<DirectoryState> state,
                                                     std::shared_ptr<core::fs::IDescriptor> descriptor,
                                                     uint32_t maxPerAsk)
    {
        auto entries = std::shared_ptr<core::fs::IDirectoryStream> {};
        while (true)
        {
            auto const wanted = co_await state->demand.pop();
            if (!wanted)
                co_return;
            if (entries == nullptr)
            {
                auto opened = co_await descriptor->readDirectory();
                if (!opened)
                {
                    auto const lock = std::scoped_lock { state->mutex };
                    endListing(*state, pump::PumpPhase::Failed, fsErrorOf(opened.error()));
                    co_return;
                }
                entries = std::shared_ptr<core::fs::IDirectoryStream> { std::move(*opened) };
            }
            auto batch = std::vector<types::DirectoryEntry> {};
            auto end = std::optional<std::pair<pump::PumpPhase, std::optional<ErrorCode>>> {};
            while (batch.size() < maxPerAsk && !end)
            {
                auto next = co_await entries->next();
                if (!next)
                    end.emplace(pump::PumpPhase::Failed, fsErrorOf(next.error()));
                else if (!next->has_value())
                    end.emplace(pump::PumpPhase::Ended, std::nullopt);
                else
                    batch.push_back(types::DirectoryEntry { .type = descriptorTypeOf((*next)->type),
                                                            .name = std::move((*next)->name) });
            }
            auto const lock = std::scoped_lock { state->mutex };
            state->read = pump::SourceRead::Idle;
            if (state->phase == pump::PumpPhase::Abandoned)
                co_return;
            std::ranges::move(batch, std::back_inserter(state->ready));
            if (end)
            {
                endListing(*state, end->first, std::move(end->second));
                co_return;
            }
            if (auto const& waker = state->streamWaker)
                waker->wake();
        }
    }
} // namespace

typed::HostResult<std::tuple<component::api::HostStream<types::DirectoryEntry>, FsFuture>> HostDescriptor::
    readDirectory(typed::HostCall& call) noexcept
{
    try
    {
        auto& store = call.context().store();
        auto state = std::make_shared<DirectoryState>(*_environment.loop);
        auto stream = component::api::HostStream<types::DirectoryEntry>::create(
            store,
            std::make_shared<DirectoryProducer>(state, _environment.limits.maxDirectoryEntriesPerRead));
        if (!stream)
            return std::unexpected { hostFailure(WasiHostFailure::HostEndRefused) };
        auto future = FsFuture::create(
            store, std::make_shared<pump::PumpFutureProducer<ErrorCode, DirectoryState>>(state));
        if (!future)
            return std::unexpected { hostFailure(WasiHostFailure::HostEndRefused) };
        pump::spawnOn(
            *_environment.loop,
            runListing(std::move(state), _descriptor, _environment.limits.maxDirectoryEntriesPerRead));
        return std::tuple { std::move(*stream), std::move(*future) };
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
    }
}

} // namespace isoline::wasi::filesystem
