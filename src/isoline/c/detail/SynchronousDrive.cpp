// SPDX-License-Identifier: Apache-2.0
#include <isoline/c/detail/SynchronousDrive.hpp>

#include <core/async/ExecutorContext.hpp>

#include <cstddef>
#include <ranges>
#include <tuple>
#include <utility>

namespace isoline::c::detail
{

DriveQueue::~DriveQueue()
{
    drain();
}

void DriveQueue::submit(std::coroutine_handle<> handle)
{
    submit(core::async::ParkedWork { .resume = handle });
}

void DriveQueue::submit(core::async::ParkedWork work)
{
    _queue.emplace_back(std::move(work));
}

ISOLINE_FIBER_SWITCH_SITE bool DriveQueue::runOne()
{
    if (_queue.empty())
        return false;
    auto entry = std::move(_queue.front());
    _queue.pop_front();
    auto const scope = core::async::ExecutorScope { *this };
    entry.resume();
    return true;
}

ISOLINE_FIBER_SWITCH_SITE void startTask(std::coroutine_handle<> handle)
{
    handle.resume();
}

void DriveQueue::discard() noexcept
{
    // Taken out of the queue first: an item's end may free the frame it owns, and that frame's end finds the
    // queue whole should it submit work.
    std::ignore = std::exchange(_queue, {});
}

void DriveQueue::drain()
{
    for ([[maybe_unused]] auto const turn: std::views::iota(std::size_t { 0 }, MaxTurns))
        if (!runOne())
            return;
}

} // namespace isoline::c::detail
