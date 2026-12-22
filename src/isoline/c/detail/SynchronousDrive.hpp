// SPDX-License-Identifier: Apache-2.0
//
// How the C layer runs the AOT cache's coroutines (plan P17a, D10): to their end, on the calling thread, with
// no thread created (spec section 9) and no event loop. Every coroutine of one cache resumes on that cache's
// DriveQueue, which the calling thread drains while it holds the cache's lock (D6): the queue is touched by
// one thread at a time, and none of core-cpp's loop affinities is involved.
#pragma once

#include <core/async/IExecutor.hpp>
#include <core/async/ParkedWork.hpp>
#include <core/async/Task.hpp>

#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <utility>

namespace isoline::c::detail
{

/// Why a drive gave up.
enum class DriveError : uint8_t
{
    NoProgress, ///< The task waits on something no queued work completes: its frame is leaked, not freed.
    Runaway,    ///< The task kept queueing work past the bound: its frame is leaked, not freed.
    Poisoned,   ///< An earlier drive on the queue gave up: the task was never started.
};

/// The executor a cache's file system resumes and blocks on: a queue its caller drains. Both the home and the
/// blocking executor of the cache's file system, so a blocking call runs when the caller drains it, on the
/// caller's thread. Not synchronised: only the holder of its cache's lock touches it.
class DriveQueue final: public core::async::IExecutor
{
  public:
    /// The most items one drive runs before it calls the task a runaway.
    static constexpr auto MaxTurns = std::size_t { 1 } << 24U;

    DriveQueue() = default;
    DriveQueue(DriveQueue const&) = delete;
    DriveQueue(DriveQueue&&) = delete;
    DriveQueue& operator=(DriveQueue const&) = delete;
    DriveQueue& operator=(DriveQueue&&) = delete;
    /// Runs what is still queued (a descriptor's close), as a blocking executor's destruction must.
    ~DriveQueue() override;

    using IExecutor::submit;

    /// Queues @p handle.
    void submit(std::coroutine_handle<> handle) override;

    /// Queues @p work.
    void submit(core::async::ParkedWork work) override;

    /// Runs the oldest item: a switch site (scripts/check-thread-local.py), never inlined.
    /// @return Whether there was one.
    bool runOne();

    /// Runs every item, those the items queue included, up to MaxTurns.
    void drain();

    /// Drops every queued item unrun, each giving up its claim on the work it would have resumed: what is
    /// left of a drive that gave up, whose borrowed arguments may be gone by the time it would run.
    void discard() noexcept;

    /// Whether nothing is queued.
    [[nodiscard]] auto empty() const noexcept -> bool { return _queue.empty(); }

  private:
    std::deque<core::async::detail::Parked> _queue; ///< What waits to run, oldest first.
};

/// Resumes @p handle, a task not yet started, on the calling thread: a switch site
/// (scripts/check-thread-local.py), never inlined, so no caller's thread-affine state is live across it.
void startTask(std::coroutine_handle<> handle);

/// Starts @p task on the calling thread and runs @p queue until it ends, then runs what it left queued.
/// @param maxTurns The most items the drive runs before it calls the task a runaway.
/// @return The task's result (rethrowing what it threw); or why the drive gave up, which may leave items
///         queued (Runaway): the caller discards them (DriveQueue::discard()) before anything they borrow
///         ends.
template <typename T>
[[nodiscard]] auto driveToEnd(DriveQueue& queue,
                              core::async::Task<T> task,
                              std::size_t maxTurns = DriveQueue::MaxTurns) -> std::expected<T, DriveError>
{
    startTask(task.handle());
    auto turns = std::size_t { 0 };
    while (!task.done())
    {
        if (turns++ == maxTurns || !queue.runOne())
        {
            // Freeing a frame something still points into would be a use after free that names nothing; a
            // leak names the coroutine (core::async::syncRunWith()).
            std::ignore = task.release();
            return std::unexpected { turns > maxTurns ? DriveError::Runaway : DriveError::NoProgress };
        }
    }
    queue.drain();
    if constexpr (std::is_void_v<T>)
    {
        task.result();
        return {};
    }
    else
        return task.result();
}

} // namespace isoline::c::detail
