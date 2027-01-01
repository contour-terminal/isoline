// SPDX-License-Identifier: Apache-2.0
#pragma once
// A context's standard streams as every interface that reaches them shares them (P14a, D13's 0.2.9
// exception): wasi:cli/stdout's pumps and WASI 0.2.9's output-streams write one OrderedOutput per stream, so
// the guest's bytes reach the stream in the order it wrote them, one write in flight; WASI 0.2.9's
// input-stream reads standard input through StandardInputState, the claim and the remainder wasi:cli/stdin's
// streams use.
//
// The loop's thread only, which is the store's (Task 17 ruling): every host call, pump and writer of a
// context runs there.

#include <core/async/AsyncQueue.hpp>
#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/NetError.hpp>
#include <core/net/StandardStreams.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <memory>
#include <optional>
#include <vector>

#include <isoline/runtime/ListBlocks.hpp>
#include <isoline/wasi/HostBytes.hpp>

namespace isoline::wasi
{

class StandardInputState;

/// Wakes the coroutines that wait for something to change: each waiter parks on a queue of its own, which
/// every wake() pushes to once.
class ProgressSignal
{
  public:
    /// @param loop The loop the waiters run on; outlives the signal.
    explicit ProgressSignal(core::net::EventLoop& loop) noexcept: _loop { &loop } {}

    /// Completes at the next wake(). Throws core::async::OperationCancelled when the awaiting task is stopped
    /// first.
    [[nodiscard]] core::async::Task<void> next();

    /// Wakes every coroutine waiting in next().
    void wake();

  private:
    /// What one wait ends with: closed, and never pushed to, so that it allocates nothing for an item.
    using Queue = core::async::AsyncQueue<uint8_t>;

    core::net::EventLoop* _loop;
    std::vector<std::weak_ptr<Queue>> _waiters {};
};

/// The most bytes one blocking write of a WASI 0.2.9 output-stream takes (the interface's own number).
inline constexpr auto MaxBlockingWrite = std::size_t { 4096 };

/// The most host bytes WASI 0.2.9's writes keep queued on a context's standard output and error.
/// @param backlog WasiLimits::maxOutputBacklog, which one blocking write may run past.
/// @return The bytes: twice those queued, since a chunk that small writes are appended to doubles as it
/// grows, and the queue's own blocks: a part-empty one at each end, and one that libc++ keeps when emptied.
[[nodiscard]] constexpr uint64_t outputQueueBytesBound(std::size_t backlog) noexcept
{
    constexpr auto QueueBytes = 3 * runtime::listBlockBytes<std::vector<std::byte>>();
    return 2 * ((2 * (uint64_t { backlog } + MaxBlockingWrite)) + QueueBytes);
}

/// Whether an OrderedOutput's writer runs.
enum class OutputWriter : uint8_t
{
    Idle,    ///< Nothing is queued: the next enqueue() starts it.
    Writing, ///< It writes the queue's chunks, one at a time.
};

/// A standard output stream of one context: its writers' bytes, written in the order they were queued, one
/// write in flight, by a coroutine on the loop that ends whenever the queue is empty. Its first write failure
/// stands: every byte queued after it is dropped, and every wait for it ends with it.
class OrderedOutput final: public std::enable_shared_from_this<OrderedOutput>
{
  public:
    /// @param loop The loop the writer runs on; outlives the output.
    /// @param output The stream written; outlives the output.
    /// @param capacity The bytes queued past which hasRoom() says no (WasiLimits::maxOutputBacklog).
    /// @param queued Counts the bytes queued, for whoever asks once the store is gone; null: nobody does.
    OrderedOutput(core::net::EventLoop& loop,
                  core::net::IOutputStream& output,
                  std::size_t capacity,
                  std::shared_ptr<HostByteBudget> queued = {}) noexcept;

    /// Queues @p bytes behind every byte queued before, and starts the writer when it is idle. Few bytes are
    /// written together with those queued just before them, so that a guest that writes one byte at a time
    /// does not make the queue hold an allocation for each.
    /// @return The mark of the queue's end after them, for written().
    [[nodiscard]] uint64_t enqueue(std::vector<std::byte> bytes);

    /// Completes once every byte queued up to @p mark is written.
    /// @return Nothing; or the output's failure.
    [[nodiscard]] core::async::Task<std::expected<void, core::net::NetError>> written(uint64_t mark);

    /// Completes once hasRoom() says so.
    [[nodiscard]] core::async::Task<void> room();

    /// The mark of the queue's end: what a flush of everything queued waits for.
    [[nodiscard]] uint64_t queuedMark() const noexcept { return _queuedMark; }

    /// The bytes queued and not yet written.
    [[nodiscard]] std::size_t pending() const noexcept { return _pending; }

    /// The most bytes that may be queued (pending() included) before hasRoom() says no.
    [[nodiscard]] std::size_t capacity() const noexcept { return _capacity; }

    /// Whether a writer may queue more now: pending() is below capacity(), or the output failed (a write
    /// meets the failure at once).
    [[nodiscard]] bool hasRoom() const noexcept { return _pending < _capacity || _failure.has_value(); }

    /// The output's first write failure; none while every write succeeded.
    [[nodiscard]] std::optional<core::net::NetError> const& failure() const noexcept { return _failure; }

  private:
    /// The writer: writes the queue's chunks until it is empty.
    [[nodiscard]] static core::async::Task<void> write(std::shared_ptr<OrderedOutput> self);

    core::net::EventLoop* _loop;
    core::net::IOutputStream* _output;
    std::size_t _capacity;
    std::deque<std::vector<std::byte>> _chunks {};
    std::size_t _pending = 0;
    HostBytesCharge _queued; ///< _pending, as the context's outputBytes() counts it.
    uint64_t _queuedMark = 0;
    uint64_t _writtenMark = 0;
    std::optional<core::net::NetError> _failure {};
    OutputWriter _writer = OutputWriter::Idle;
    ProgressSignal _progress;
};

/// Where a StandardInputReader's input stands.
enum class InputPhase : uint8_t
{
    Open,   ///< More may come.
    Ended,  ///< The input ended: what is kept is all there is.
    Failed, ///< A read failed (failure()).
};

/// Whether a StandardInputReader reads now.
enum class InputFill : uint8_t
{
    Idle,    ///< No read is in flight.
    Reading, ///< A fill() reads, holding the input's claim.
};

/// Standard input as WASI 0.2.9's input-streams read it: the bytes are StandardInputState's remainder, which
/// a fill() tops up by one read while it holds the input's claim, so that a wasi:cli/stdin stream that
/// follows gets them first, as it gets those a dropped stream left.
class StandardInputReader final: public std::enable_shared_from_this<StandardInputReader>
{
  public:
    /// @param loop The loop fills run on; outlives the reader.
    /// @param state Standard input's state, shared with wasi:cli/stdin's streams.
    /// @param input The input stream; outlives the reader.
    /// @param maxChunk The most bytes one fill reads (WasiLimits::maxReadChunk), below the remainder's cap.
    StandardInputReader(core::net::EventLoop& loop,
                        std::shared_ptr<StandardInputState> state,
                        core::net::IInputStream& input,
                        std::size_t maxChunk) noexcept;

    /// Takes at most @p maxBytes of the bytes kept, the oldest first; none when none are.
    [[nodiscard]] std::vector<std::byte> take(std::size_t maxBytes);

    /// Whether bytes are kept, the input ended, or it failed: what a read does not wait for.
    [[nodiscard]] bool isSettled() const;

    /// Where the input stands.
    [[nodiscard]] InputPhase phase() const noexcept { return _phase; }

    /// The failure, in Failed: why a read failed, or that another stream held the input.
    [[nodiscard]] std::optional<core::net::NetError> const& failure() const noexcept { return _failure; }

    /// Completes once isSettled(): at once when it is, else after one read of the input (or another
    /// fill's). Throws core::async::OperationCancelled when the awaiting task is stopped first.
    [[nodiscard]] core::async::Task<void> fill();

  private:
    /// One read of the input into the remainder, under the input's claim.
    [[nodiscard]] static core::async::Task<void> readOnce(std::shared_ptr<StandardInputReader> self);

    std::shared_ptr<StandardInputState> _state;
    core::net::IInputStream* _input;
    std::size_t _maxChunk;
    InputPhase _phase = InputPhase::Open;
    InputFill _fill = InputFill::Idle;
    std::optional<core::net::NetError> _failure {};
    ProgressSignal _progress;
};

} // namespace isoline::wasi
