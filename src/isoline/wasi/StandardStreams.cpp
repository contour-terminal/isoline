// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/StandardStreams.hpp>

#include <algorithm>
#include <tuple>
#include <utility>

#include <isoline/wasi/Pump.hpp>
#include <isoline/wasi/WasiContext.hpp>

namespace isoline::wasi
{

namespace
{
    /// Releases standard input's claim and ends a fill however it ends, its waiters woken.
    class FillScope
    {
      public:
        FillScope(StandardInputState& state, InputFill& fill, ProgressSignal& progress) noexcept:
            _state { &state }, _fill { &fill }, _progress { &progress }
        {
        }
        FillScope(FillScope const&) = delete;
        FillScope& operator=(FillScope const&) = delete;
        FillScope(FillScope&&) = delete;
        FillScope& operator=(FillScope&&) = delete;

        ~FillScope()
        {
            _state->release();
            *_fill = InputFill::Idle;
            _progress->wake();
        }

      private:
        StandardInputState* _state;
        InputFill* _fill;
        ProgressSignal* _progress;
    };

    /// The most bytes of a chunk that small writes are appended to.
    constexpr auto SharedChunk = MaxBlockingWrite;
} // namespace

core::async::Task<void> ProgressSignal::next()
{
    auto const queue = std::make_shared<Queue>(*_loop, core::async::AsyncQueueOptions { .capacity = 1 });
    // A waiter stopped before a wake() leaves its entry behind, which pins its queue's allocation: dropped
    // here, so that a guest that polls a stalled output against a timer, again and again, holds no more
    // entries than waiters.
    std::erase_if(_waiters, [](std::weak_ptr<Queue> const& waiter) { return waiter.expired(); });
    _waiters.push_back(queue);
    std::ignore = co_await queue->pop();
}

void ProgressSignal::wake()
{
    for (auto const& waiter: std::exchange(_waiters, {}))
        if (auto const queue = waiter.lock())
            queue->close();
}

OrderedOutput::OrderedOutput(core::net::EventLoop& loop,
                             core::net::IOutputStream& output,
                             std::size_t capacity,
                             std::shared_ptr<HostByteBudget> queued) noexcept:
    _loop { &loop },
    _output { &output },
    _capacity { capacity },
    _queued { std::move(queued) },
    _progress { loop }
{
}

uint64_t OrderedOutput::enqueue(std::vector<std::byte> bytes)
{
    if (bytes.empty())
        return _queuedMark;
    auto const size = bytes.size();
    _queuedMark += size;
    // A failed output writes nothing more: the bytes count as written, and every wait for them sees the
    // failure.
    if (_failure)
    {
        _writtenMark = _queuedMark;
        return _queuedMark;
    }
    if (!_chunks.empty() && size < SharedChunk && _chunks.back().size() <= SharedChunk - size)
        _chunks.back().insert(_chunks.back().end(), bytes.begin(), bytes.end());
    else
        _chunks.push_back(std::move(bytes));
    _pending += size;
    std::ignore = _queued.resize(_pending);
    if (_writer == OutputWriter::Idle)
    {
        _writer = OutputWriter::Writing;
        detail::spawnOn(*_loop, write(shared_from_this()));
    }
    return _queuedMark;
}

core::async::Task<std::expected<void, core::net::NetError>> OrderedOutput::written(uint64_t mark)
{
    auto const self = shared_from_this();
    while (self->_writtenMark < mark && !self->_failure)
        co_await self->_progress.next();
    if (self->_failure)
        co_return std::unexpected { *self->_failure };
    co_return std::expected<void, core::net::NetError> {};
}

core::async::Task<void> OrderedOutput::room()
{
    auto const self = shared_from_this();
    while (!self->hasRoom())
        co_await self->_progress.next();
}

core::async::Task<void> OrderedOutput::write(std::shared_ptr<OrderedOutput> self)
{
    while (!self->_chunks.empty())
    {
        auto chunk = std::move(self->_chunks.front());
        self->_chunks.pop_front();
        auto const size = chunk.size();
        auto const written = self->_failure ? std::expected<std::size_t, core::net::NetError> { size }
                                            : co_await self->_output->write(std::move(chunk));
        if (!written && !self->_failure)
            self->_failure = written.error();
        self->_pending -= size;
        std::ignore = self->_queued.resize(self->_pending);
        self->_writtenMark += size;
        self->_progress.wake();
    }
    self->_writer = OutputWriter::Idle;
}

StandardInputReader::StandardInputReader(core::net::EventLoop& loop,
                                         std::shared_ptr<StandardInputState> state,
                                         core::net::IInputStream& input,
                                         std::size_t maxChunk) noexcept:
    _state { std::move(state) },
    _input { &input },
    _maxChunk { std::max<std::size_t>(std::min(maxChunk, _state->maxRemainder()), 1) },
    _progress { loop }
{
}

std::vector<std::byte> StandardInputReader::take(std::size_t maxBytes)
{
    return _state->takeRemainder(maxBytes);
}

bool StandardInputReader::isSettled() const
{
    return _phase != InputPhase::Open || _state->hasRemainder();
}

core::async::Task<void> StandardInputReader::fill()
{
    auto const self = shared_from_this();
    if (self->isSettled())
        co_return;
    if (self->_fill == InputFill::Reading)
    {
        co_await self->_progress.next();
        co_return;
    }
    co_await readOnce(self);
}

core::async::Task<void> StandardInputReader::readOnce(std::shared_ptr<StandardInputReader> self)
{
    // A wasi:cli/stdin stream that reads holds the input: this stream fails, as a second stdin stream does.
    if (self->_state->claim() == StdinClaim::Refused)
    {
        self->_phase = InputPhase::Failed;
        self->_failure = core::net::makeNetError(
            core::net::NetErrorCode::BadHandle, 0, "standard input is read by another stream");
        self->_progress.wake();
        co_return;
    }
    self->_fill = InputFill::Reading;
    auto const scope = FillScope { *self->_state, self->_fill, self->_progress };
    auto read = co_await self->_input->read(self->_maxChunk);
    if (!read)
    {
        self->_phase = InputPhase::Failed;
        self->_failure = std::move(read.error());
        co_return;
    }
    if (!read->bytes.empty())
        self->_state->giveBack(std::move(read->bytes));
    if (read->end == core::net::InputEnd::Reached)
        self->_phase = InputPhase::Ended;
}

} // namespace isoline::wasi
