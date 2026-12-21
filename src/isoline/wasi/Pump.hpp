// SPDX-License-Identifier: Apache-2.0
#pragma once
// The byte pumps between a WASI host's sources and sinks and a guest's streams (P14a Task 13, D7): a stream
// the guest reads is a P12 IStreamProducer over a coroutine spawned on the event loop, which reads one chunk
// from its source whenever the guest asks for bytes and none are ready (the demand signal is a
// core::async::AsyncQueue); a stream the guest writes is an IStreamConsumer whose chunks a coroutine writes
// through to its sink, one at a time, before the guest's write completes. Each comes with a future the pump
// resolves when it ends. A pump holds shares of its source or sink, never a host object or a raw pointer into
// one, so the guest may drop the handle a stream came from while the stream lives.

#include <core/async/AsyncQueue.hpp>
#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/api/HostStreams.hpp>

namespace isoline::wasi
{

/// Whether a chunk a source read ends its input.
enum class ChunkEnd : uint8_t
{
    More,    ///< More may follow.
    Reached, ///< The input ended with this chunk (which may be empty).
};

/// What one IByteSource::read() returned.
struct ByteChunk
{
    std::vector<std::byte> bytes;  ///< What was read; at most what was asked for.
    ChunkEnd end = ChunkEnd::More; ///< Whether the input ended.
};

/// What a pump to a guest reads from (a file at advancing offsets, standard input).
/// @tparam Error The WIT error a read fails with, which the pump's future carries.
template <typename Error>
class IByteSource
{
  public:
    virtual ~IByteSource() = default;

    /// Reads at most @p maxBytes (never 0).
    /// @return The chunk; or why not, which ends the pump.
    [[nodiscard]] virtual core::async::Task<std::expected<ByteChunk, Error>> read(std::size_t maxBytes) = 0;

    /// Takes back bytes the pump read but the guest never took, as the guest dropped the stream; they are
    /// the oldest first. A source that cannot keep them forgets them.
    /// @param bytes The bytes.
    virtual void unread(std::vector<std::byte> bytes) noexcept = 0;

    /// The guest dropped the stream while a read may wait: makes a waiting read return now, its result
    /// unheard, so that the pump ends and releases the source. A read that never waits long has nothing to
    /// do. Called on the loop's thread; no read starts after it.
    virtual void abandon() noexcept = 0;

  protected:
    IByteSource() = default;
    IByteSource(IByteSource const&) = default;
    IByteSource& operator=(IByteSource const&) = default;
    IByteSource(IByteSource&&) = default;
    IByteSource& operator=(IByteSource&&) = default;
};

/// What a pump from a guest writes to (a file, standard output).
/// @tparam Error The WIT error a write fails with, which the pump's future carries.
template <typename Error>
class IByteSink
{
  public:
    virtual ~IByteSink() = default;

    /// Writes @p bytes through (no buffering past the call).
    /// @return How many were written; or why not, which ends the pump.
    [[nodiscard]] virtual core::async::Task<std::expected<std::size_t, Error>> write(
        std::vector<std::byte> bytes) = 0;

    /// The guest closed its stream: nothing more is written.
    /// @return Nothing; or why not, which the pump's future carries.
    [[nodiscard]] virtual core::async::Task<std::expected<void, Error>> finish() = 0;

  protected:
    IByteSink() = default;
    IByteSink(IByteSink const&) = default;
    IByteSink& operator=(IByteSink const&) = default;
    IByteSink(IByteSink&&) = default;
    IByteSink& operator=(IByteSink&&) = default;
};

/// The future a pump resolves: `future<result<_, error-code>>`.
template <typename Error>
using PumpFuture = component::api::HostFuture<std::expected<component::api::typed::Unit, Error>>;

/// What pumpToGuest() gives the guest: the stream it reads and the future of how it ended.
template <typename Error>
using GuestReadable = std::tuple<component::api::HostStream<uint8_t>, PumpFuture<Error>>;

namespace detail
{
    /// Where a pump is.
    enum class PumpPhase : uint8_t
    {
        Running,   ///< It copies.
        Ended,     ///< Its input ended (to the guest), or the guest closed its stream and the sink finished.
        Failed,    ///< Its source or sink failed: the future carries the error.
        Abandoned, ///< The guest dropped the stream it read (to the guest only).
    };

    /// Whether the pump to a guest reads its source.
    enum class SourceRead : uint8_t
    {
        Idle,   ///< No read is wanted.
        Wanted, ///< The guest asked for bytes: a read is wanted or runs.
    };

    /// Where the chunk a guest wrote last is (a pump from a guest).
    enum class ChunkWrite : uint8_t
    {
        None,           ///< No chunk: the next write of the guest is read.
        Writing,        ///< The sink writes it; the guest's write waits for it.
        WritingUnheard, ///< The sink writes it; the guest cancelled its write, and hears nothing of it.
        Written,        ///< Written: the guest's write completes when it is asked again.
        WrittenUnheard, ///< Written, for a cancelled write: the next write of the guest is read.
    };

    /// Runs @p task on @p loop: spawned from the loop's own thread in its next turn (EventLoop::spawn() is
    /// for the loop's thread only, and a host call runs on the store's).
    inline void spawnOn(core::net::EventLoop& loop, core::async::Task<void> task)
    {
        auto held = std::make_shared<core::async::Task<void>>(std::move(task));
        loop.post([&loop, held] { loop.spawn(std::move(*held)); });
    }

    /// The callback writeBytes()'s requirement offers a destination's writeDirect(): a named type rather than
    /// a lambda, as Clang 22 crashes mangling a lambda of a requires-expression (its JSON AST dump, which the
    /// lint enum-tables-current reads). Declared only: the requirement never calls it.
    struct DirectFillProbe
    {
        /// Writes into @p into. @return How many elements it wrote.
        uint32_t operator()(std::span<std::byte> into) const noexcept;
    };

    /// The callback readBytes()'s requirement offers a source's readDirect(), as DirectFillProbe is
    /// writeBytes()'s. Declared only.
    struct DirectTakeProbe
    {
        /// Reads out of @p from. @return How many elements it read.
        uint32_t operator()(std::span<std::byte const> from) const noexcept;
    };

    /// Writes as many of @p bytes as @p destination takes: in place where it offers direct bytes, else by
    /// lowering them. A template, so that the branch a host does not take is never instantiated.
    /// @return How many it wrote.
    template <typename Destination>
    [[nodiscard]] std::size_t writeBytes(Destination& destination, std::span<std::byte const> bytes)
    {
        if constexpr (requires { destination.writeDirect(DirectFillProbe {}); })
            return destination.writeDirect([bytes](std::span<std::byte> into) {
                auto const count = std::min(into.size(), bytes.size());
                std::memcpy(into.data(), bytes.data(), count);
                return static_cast<uint32_t>(count);
            });
        else
        {
            auto const count = std::min<std::size_t>(bytes.size(), destination.remaining());
            auto elements = std::vector<uint8_t>(count);
            std::memcpy(elements.data(), bytes.data(), count);
            return destination.write(std::span<uint8_t const> { elements }).value_or(0);
        }
    }

    /// Reads at most @p count of what @p source offers: in place where it offers direct bytes, else by
    /// lifting them.
    template <typename Source>
    [[nodiscard]] std::vector<std::byte> readBytes(Source& source, uint32_t count)
    {
        auto bytes = std::vector<std::byte> {};
        if constexpr (requires { source.readDirect(DirectTakeProbe {}); })
            std::ignore = source.readDirect([&bytes, count](std::span<std::byte const> offered) {
                auto const taken = std::min<std::size_t>(offered.size(), count);
                bytes.assign(offered.begin(), offered.begin() + static_cast<std::ptrdiff_t>(taken));
                return static_cast<uint32_t>(taken);
            });
        else if (auto const elements = source.read(count))
            for (auto const element: *elements)
                bytes.push_back(static_cast<std::byte>(element));
        return bytes;
    }

    /// The future both pumps resolve: pending while the pump runs, then ok or its error.
    template <typename Error, typename State>
    class PumpFutureProducer final:
        public component::api::IFutureProducer<std::expected<component::api::typed::Unit, Error>>
    {
      public:
        using Value = std::expected<component::api::typed::Unit, Error>;

        explicit PumpFutureProducer(std::shared_ptr<State> state) noexcept: _state { std::move(state) } {}

        [[nodiscard]] std::expected<
            std::variant<component::api::FuturePending, Value, component::api::FutureCancelled>,
            isoline::runtime::HostFailure>
        produce(component::api::HostComponentContext& /*context*/,
                component::api::Finish finish,
                component::api::Waker const& waker) noexcept override
        {
            auto const lock = std::scoped_lock { _state->mutex };
            switch (_state->phase)
            {
                case PumpPhase::Running: break;
                case PumpPhase::Ended:
                case PumpPhase::Abandoned: return Value { component::api::typed::Unit {} };
                case PumpPhase::Failed: return Value { std::unexpect, *_state->error };
            }
            if (finish == component::api::Finish::Yes)
                return component::api::FutureCancelled {}; // uncovered(future-read-cancelled)
            _state->futureWaker = waker;
            return component::api::FuturePending {};
        }

      private:
        std::shared_ptr<State> _state;
    };

    /// What a pump to a guest shares between the guest's stream (the store's thread) and its coroutine (the
    /// loop's).
    template <typename Error>
    struct ToGuestState
    {
        /// @param loop The loop the coroutine runs on, the demand queue's executor.
        explicit ToGuestState(core::net::EventLoop& eventLoop):
            loop { &eventLoop }, demand { eventLoop, core::async::AsyncQueueOptions { .capacity = 1 } }
        {
        }

        core::net::EventLoop* loop; ///< Where the coroutine runs.

        std::mutex mutex;                                 ///< Guards everything below but the queue.
        std::vector<std::byte> ready;                     ///< Read, not yet taken by the guest.
        PumpPhase phase = PumpPhase::Running;             ///< Where the pump is.
        std::optional<Error> error;                       ///< Why it failed.
        std::optional<component::api::Waker> streamWaker; ///< The guest's read waiting for bytes.
        std::optional<component::api::Waker> futureWaker; ///< The guest's read of the future.
        SourceRead read = SourceRead::Idle;               ///< Whether a read of the source is wanted or runs.
        core::async::AsyncQueue<uint8_t> demand;          ///< A read is wanted; closed when abandoned.
        std::weak_ptr<IByteSource<Error>> source;         ///< What the coroutine reads, while it does.
    };

    /// The guest's stream of a pump to it.
    template <typename Error>
    class ToGuestProducer final: public component::api::IStreamProducer<uint8_t>
    {
      public:
        explicit ToGuestProducer(std::shared_ptr<ToGuestState<Error>> state) noexcept:
            _state { std::move(state) }
        {
        }
        ToGuestProducer(ToGuestProducer const&) = delete;
        ToGuestProducer& operator=(ToGuestProducer const&) = delete;
        ToGuestProducer(ToGuestProducer&&) = delete;
        ToGuestProducer& operator=(ToGuestProducer&&) = delete;

        /// The guest dropped the stream (or the store ended): the coroutine stops and gives back what it
        /// read. A read of the source that waits (a connection whose peer sends nothing) is abandoned on the
        /// loop's thread, so that the source is released now rather than when its input moves.
        ~ToGuestProducer() override
        {
            auto const lock = std::scoped_lock { _state->mutex };
            if (_state->phase == PumpPhase::Running)
                _state->phase = PumpPhase::Abandoned;
            _state->streamWaker.reset();
            _state->demand.close();
            if (auto const& waker = _state->futureWaker)
                waker->wake(); // uncovered(future-waiting-at-drop)
            if (_state->read == SourceRead::Wanted)
                abandonSource();
        }

        [[nodiscard]] std::expected<component::api::Progress, isoline::runtime::HostFailure> produce(
            component::api::HostComponentContext& /*context*/,
            component::api::Destination<uint8_t>& destination,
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
                auto const written = writeBytes(destination, _state->ready);
                _state->ready.erase(_state->ready.begin(),
                                    _state->ready.begin() + static_cast<std::ptrdiff_t>(written));
                return component::api::Progress::Completed;
            }
            if (_state->phase != PumpPhase::Running)
                return component::api::Progress::Dropped;
            _state->streamWaker = waker;
            if (_state->read == SourceRead::Idle)
            {
                _state->read = SourceRead::Wanted;
                std::ignore = _state->demand.push(uint8_t { 1 });
            }
            return component::api::Progress::Pending;
        }

      private:
        /// Abandons the source's waiting read on the loop's thread. Under the lock.
        void abandonSource() noexcept
        {
            try
            {
                _state->loop->post([source = _state->source] {
                    if (auto const held = source.lock())
                        held->abandon();
                });
            }
            catch (std::bad_alloc const&)
            {
                // No memory to post: the read ends when the source's input moves, as before.
                // uncovered-begin(out-of-memory)
                return;
            }
            // uncovered-end(out-of-memory)
        }

        std::shared_ptr<ToGuestState<Error>> _state;
    };

    /// The coroutine of a pump to a guest: one read of @p source per demand, until the input ends, a read
    /// fails, or the guest drops the stream (then the bytes it never took go back to @p source).
    template <typename Error>
    [[nodiscard]] core::async::Task<void> runToGuest(std::shared_ptr<ToGuestState<Error>> state,
                                                     std::shared_ptr<IByteSource<Error>> source,
                                                     std::size_t maxChunk)
    {
        while (true)
        {
            auto const wanted = co_await state->demand.pop();
            if (!wanted)
                break;
            {
                // A demand the guest dropped the stream after: no read starts (its abandon() has run, or
                // runs on this thread after this turn).
                auto const lock = std::scoped_lock { state->mutex };
                if (state->phase == PumpPhase::Abandoned)
                    break; // uncovered(demand-after-drop)
            }
            auto chunk = co_await source->read(maxChunk);
            auto const lock = std::scoped_lock { state->mutex };
            state->read = SourceRead::Idle;
            if (chunk)
                state->ready.insert(state->ready.end(), chunk->bytes.begin(), chunk->bytes.end());
            if (state->phase == PumpPhase::Abandoned)
                break;
            if (!chunk)
            {
                state->phase = PumpPhase::Failed;
                state->error = std::move(chunk.error());
            }
            else if (chunk->end == ChunkEnd::Reached)
                state->phase = PumpPhase::Ended;
            if (auto const& waker = state->streamWaker)
                waker->wake();
            if (state->phase != PumpPhase::Running)
            {
                if (auto const& waker = state->futureWaker)
                    waker->wake(); // uncovered(future-waiting-at-end)
                co_return;
            }
        }
        auto leftover = std::vector<std::byte> {};
        {
            auto const lock = std::scoped_lock { state->mutex };
            leftover = std::exchange(state->ready, {});
        }
        if (!leftover.empty())
            source->unread(std::move(leftover));
    }

    /// What a pump from a guest shares between the guest's stream (the store's thread) and its coroutine.
    template <typename Error>
    struct FromGuestState
    {
        /// @param loop The loop the coroutine runs on, the chunk queue's executor.
        explicit FromGuestState(core::net::EventLoop& loop):
            chunks { loop, core::async::AsyncQueueOptions { .capacity = 2 } }
        {
        }

        std::mutex mutex;                                 ///< Guards everything below but the queue.
        PumpPhase phase = PumpPhase::Running;             ///< Where the pump is.
        std::optional<Error> error;                       ///< Why it failed.
        std::optional<component::api::Waker> streamWaker; ///< The guest's write waiting for its chunk.
        std::optional<component::api::Waker> futureWaker; ///< The guest's read of the future.
        ChunkWrite chunk = ChunkWrite::None; ///< The chunk the guest wrote last, as the sink writes it.
        core::async::AsyncQueue<std::vector<std::byte>> chunks; ///< Chunks to write; an empty one ends.
    };

    /// The guest's stream of a pump from it.
    template <typename Error>
    class FromGuestConsumer final: public component::api::IStreamConsumer<uint8_t>
    {
      public:
        FromGuestConsumer(std::shared_ptr<FromGuestState<Error>> state, std::size_t maxChunk) noexcept:
            _state { std::move(state) }, _maxChunk { maxChunk }
        {
        }
        FromGuestConsumer(FromGuestConsumer const&) = delete;
        FromGuestConsumer& operator=(FromGuestConsumer const&) = delete;
        FromGuestConsumer(FromGuestConsumer&&) = delete;
        FromGuestConsumer& operator=(FromGuestConsumer&&) = delete;

        /// The guest closed the stream (or the store ended): the coroutine writes what it holds, then
        /// finishes.
        ~FromGuestConsumer() override
        {
            auto const lock = std::scoped_lock { _state->mutex };
            _state->streamWaker.reset();
            std::ignore = _state->chunks.push(std::vector<std::byte> {});
        }

        [[nodiscard]] std::expected<component::api::Progress, isoline::runtime::HostFailure> consume(
            component::api::HostComponentContext& /*context*/,
            component::api::Source<uint8_t>& source,
            component::api::Finish finish,
            component::api::Waker const& waker) noexcept override
        {
            auto const lock = std::scoped_lock { _state->mutex };
            if (_state->phase == PumpPhase::Failed)
                return component::api::Progress::Dropped;
            auto const chunk = std::exchange(_state->chunk, ChunkWrite::None);
            switch (chunk)
            {
                case ChunkWrite::None:
                case ChunkWrite::WrittenUnheard: break;
                case ChunkWrite::Written: return component::api::Progress::Completed;
                // uncovered-begin(chunk-in-flight-reread)
                case ChunkWrite::Writing:
                case ChunkWrite::WritingUnheard:
                    if (finish == component::api::Finish::Yes)
                    {
                        _state->chunk = ChunkWrite::WritingUnheard;
                        _state->streamWaker.reset();
                        return component::api::Progress::Cancelled;
                    }
                    _state->chunk = chunk;
                    _state->streamWaker = waker;
                    return component::api::Progress::Pending;
                    // uncovered-end(chunk-in-flight-reread)
            }
            if (finish == component::api::Finish::Yes)
                return component::api::Progress::Cancelled; // uncovered(cancel-after-chunk)
            if (source.remaining() == 0)
                return component::api::Progress::Completed;
            auto bytes = readBytes(
                source, static_cast<uint32_t>(std::min<std::size_t>(_maxChunk, source.remaining())));
            _state->chunk = ChunkWrite::Writing;
            _state->streamWaker = waker;
            std::ignore = _state->chunks.push(std::move(bytes));
            return component::api::Progress::Pending;
        }

      private:
        std::shared_ptr<FromGuestState<Error>> _state;
        std::size_t _maxChunk;
    };

    /// The coroutine of a pump from a guest: writes each chunk through to @p sink, then finishes it once the
    /// guest closed its stream; a failure of either ends the pump.
    template <typename Error>
    [[nodiscard]] core::async::Task<void> runFromGuest(std::shared_ptr<FromGuestState<Error>> state,
                                                       std::shared_ptr<IByteSink<Error>> sink)
    {
        while (true)
        {
            auto chunk = co_await state->chunks.pop();
            if (!chunk || chunk->empty())
                break;
            auto const written = co_await sink->write(std::move(*chunk));
            auto const lock = std::scoped_lock { state->mutex };
            state->chunk =
                state->chunk == ChunkWrite::WritingUnheard ? ChunkWrite::WrittenUnheard : ChunkWrite::Written;
            if (!written)
            {
                state->phase = PumpPhase::Failed;
                state->error = written.error();
            }
            if (auto const& waker = state->streamWaker)
                waker->wake();
            if (state->phase == PumpPhase::Failed)
            {
                if (auto const& waker = state->futureWaker)
                    waker->wake(); // uncovered(future-waiting-at-end)
                co_return;
            }
        }
        auto const finished = co_await sink->finish();
        auto const lock = std::scoped_lock { state->mutex };
        if (finished)
            state->phase = PumpPhase::Ended;
        else
        {
            state->phase = PumpPhase::Failed;
            state->error = finished.error();
        }
        if (auto const& waker = state->futureWaker)
            waker->wake();
    }
} // namespace detail

/// A stream that ends at once, and its future failed with @p error: what a function that cannot read
/// gives the guest (a second reader of standard input).
/// @return Them; or the store's refusal.
template <typename Error>
[[nodiscard]] std::expected<GuestReadable<Error>, component::api::ComponentCallError> failedToGuest(
    component::api::ComponentStore& store, core::net::EventLoop& loop, Error error)
{
    auto state = std::make_shared<detail::ToGuestState<Error>>(loop);
    state->phase = detail::PumpPhase::Failed;
    state->error = std::move(error);
    auto stream = component::api::HostStream<uint8_t>::create(
        store, std::make_shared<detail::ToGuestProducer<Error>>(state));
    if (!stream)
        return std::unexpected { std::move(stream.error()) };
    auto future = PumpFuture<Error>::create(
        store, std::make_shared<detail::PumpFutureProducer<Error, detail::ToGuestState<Error>>>(state));
    if (!future)
        return std::unexpected { std::move(future.error()) };
    return GuestReadable<Error> { std::move(*stream), std::move(*future) };
}

/// A future failed with @p error: what a function that cannot write gives the guest (a second send of a TCP
/// socket).
/// @return It; or the store's refusal.
template <typename Error>
[[nodiscard]] std::expected<PumpFuture<Error>, component::api::ComponentCallError> failedFuture(
    component::api::ComponentStore& store, core::net::EventLoop& loop, Error error)
{
    auto state = std::make_shared<detail::ToGuestState<Error>>(loop);
    state->phase = detail::PumpPhase::Failed;
    state->error = std::move(error);
    return PumpFuture<Error>::create(
        store, std::make_shared<detail::PumpFutureProducer<Error, detail::ToGuestState<Error>>>(state));
}

/// Copies @p source into a stream the guest reads, a chunk of at most @p maxChunk bytes whenever the guest
/// asks for bytes and none are ready, until the source ends, fails, or the guest drops the stream; the
/// future resolves then (ok, or the source's error). The coroutine runs on @p loop and holds @p source's
/// share; the host's objects it holds none of (D7). Called on the store's thread, from a host function.
/// @return The stream and the future, for the guest; or the store's refusal, nothing started.
template <typename Error>
[[nodiscard]] std::expected<GuestReadable<Error>, component::api::ComponentCallError> pumpToGuest(
    component::api::ComponentStore& store,
    core::net::EventLoop& loop,
    std::shared_ptr<IByteSource<Error>> source,
    std::size_t maxChunk)
{
    auto state = std::make_shared<detail::ToGuestState<Error>>(loop);
    state->source = source;
    auto stream = component::api::HostStream<uint8_t>::create(
        store, std::make_shared<detail::ToGuestProducer<Error>>(state));
    if (!stream)
        return std::unexpected { std::move(stream.error()) };
    auto future = PumpFuture<Error>::create(
        store, std::make_shared<detail::PumpFutureProducer<Error, detail::ToGuestState<Error>>>(state));
    if (!future)
        return std::unexpected { std::move(future.error()) };
    detail::spawnOn(loop,
                    detail::runToGuest<Error>(state, std::move(source), std::max<std::size_t>(maxChunk, 1)));
    return GuestReadable<Error> { std::move(*stream), std::move(*future) };
}

/// Copies the stream the guest passed (@p data) into @p sink, each chunk of at most @p maxChunk bytes
/// written through before the guest's write completes, until the guest closes it (the sink is finished
/// then) or a write fails (the guest's next write sees the stream dropped); the future resolves then. The
/// coroutine runs on @p loop and holds @p sink's share. Called on the store's thread, from a host function.
/// @return The future, for the guest; or the store's refusal, nothing started.
template <typename Error>
[[nodiscard]] std::expected<PumpFuture<Error>, component::api::ComponentCallError> pumpFromGuest(
    component::api::ComponentStore& store,
    core::net::EventLoop& loop,
    component::api::typed::PassedStream<uint8_t> const& data,
    std::shared_ptr<IByteSink<Error>> sink,
    std::size_t maxChunk)
{
    auto stream = component::api::HostStream<uint8_t>::adopt(store, data.value());
    if (!stream)
        return std::unexpected { std::move(stream.error()) }; // uncovered(store-refused-end)
    auto state = std::make_shared<detail::FromGuestState<Error>>(loop);
    auto future = PumpFuture<Error>::create(
        store, std::make_shared<detail::PumpFutureProducer<Error, detail::FromGuestState<Error>>>(state));
    if (!future)
        return std::unexpected { std::move(future.error()) }; // uncovered(store-refused-end)
    if (auto piped = component::api::HostStream<uint8_t>::pipe(
            *stream,
            std::make_shared<detail::FromGuestConsumer<Error>>(state, std::max<std::size_t>(maxChunk, 1)));
        !piped)
        return std::unexpected { std::move(piped.error()) }; // uncovered(store-refused-end)
    detail::spawnOn(loop, detail::runFromGuest<Error>(state, std::move(sink)));
    return std::move(*future);
}

} // namespace isoline::wasi
