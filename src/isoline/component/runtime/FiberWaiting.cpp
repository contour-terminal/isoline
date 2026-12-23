// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/FiberWaiting.hpp>

#include <utility>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/Threads.hpp>

namespace isoline::component::runtime
{

using isoline::runtime::ParkEnd;

void FiberWaiter::park(isoline::runtime::WaitRecord& record,
                       isoline::runtime::ParkDeadline const& deadline,
                       isoline::runtime::Interrupter const& interrupter) noexcept
{
    auto const ended = AtomicWaitEnded {
        .record = &record, .deadline = &deadline, .interrupter = &interrupter, .clock = _clock
    };
    // A notify between the enqueue and the park, or an interrupt, ends the wait before it suspends: no fiber
    // need suspend for it, and no lost wakeup either way.
    if (isReady(ended))
        return;
    // The innermost thread of the current stack: a call on its caller's stack is a seatless one, whose block
    // returns BlockSync, and the host's stack outside any call has none.
    auto* const thread = _scheduler->innermostThread();
    if (thread == nullptr)
    {
        record.parkEnd = ParkEnd::Refused;
        return;
    }
    // A tick resumes the thread only once the predicate holds; anything else that resumes it (none does
    // today) finds it still waiting, and it suspends again.
    while (!isReady(ended))
    {
        auto waited = thread->waitUntil(ended, Cancellable::No);
        if (waited)
            continue;
        if (waited.error().code == canonical::TrapCode::BlockSync)
        {
            record.parkEnd = ParkEnd::Refused;
            return;
        }
        // Unwound: the store's lockdown or end unwinds the fiber. The wait unlinks its record before the
        // fiber's stack goes, and traps; the carrier tells the guest call why.
        _pendingTrap->raise(std::move(waited.error()));
        record.parkEnd = ParkEnd::Abandoned;
        return;
    }
}

void FiberWaiter::unpark(isoline::runtime::WaitRecord& /*record*/) noexcept
{
    // Never resumes the fiber here, on the notifier's thread: the loop does, on the store's.
    _scheduler->wakeLoop();
}

} // namespace isoline::component::runtime
