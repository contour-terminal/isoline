// SPDX-License-Identifier: Apache-2.0
#pragma once
// WaitPolicy::Suspend (P21 Task 19): a guest's memory.atomic.wait suspends the component thread's fiber
// instead of parking the store's OS thread, so that the thread runs the store's other component threads
// meanwhile. A notify from any OS thread wakes the store's loop, which resumes the fiber on the store's
// thread.

#include <memory>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/InterruptWake.hpp>
#include <isoline/runtime/Waiting.hpp>

namespace isoline::component::runtime
{

class Scheduler;

/// The waiter of a component store's core store (WaitPolicy::Suspend): it parks a wait by making the
/// scheduler's current thread wait on AtomicWaitEnded, which suspends its fiber, and wakes it by waking the
/// store's loop, which resumes the fiber once the wait may end.
///
/// park() runs on the store's thread, on a component thread's fiber. A wait with no fiber of its own to
/// suspend (a call on its caller's stack, Seatless, or the host's stack outside any thread) does not park:
/// it is refused (ParkEnd::Refused), and traps WaitNotAllowed. A fiber unwound while it waits (the store's
/// lockdown or end) gives the wait up (ParkEnd::Abandoned), its Unwound trap raised into the store's carrier,
/// so the guest call ends with the unwind and never runs on as if woken.
///
/// unpark() runs on any OS thread, under the notifier's stripe lock: it only wakes the loop
/// (Scheduler::wakeLoop()), whose lock it takes after the stripe's, and never resumes the fiber there. The
/// record lives on the suspended fiber's stack, so it stays alive until the fiber resumes and leaves the
/// wait, which takes the stripe lock first.
class FiberWaiter final: public isoline::runtime::IAtomicWaiter
{
  public:
    /// A waiter suspending the fibers of @p scheduler.
    /// @param scheduler The store's scheduler: whose current thread park() suspends, and whose loop unpark()
    ///                  wakes; referenced, so it must outlive every park and unpark.
    /// @param clock What every deadline is measured on: the clock of the environment the loop parks through.
    /// @param pendingTrap The store's carrier of a trap crossing core frames, which an unwound wait's
    ///                    Unwound trap is raised into.
    FiberWaiter(Scheduler& scheduler,
                isoline::runtime::IMonotonicClock const& clock,
                canonical::PendingTrap& pendingTrap) noexcept:
        _scheduler { &scheduler }, _clock { &clock }, _pendingTrap { &pendingTrap }
    {
    }

    /// Suspends the current component thread's fiber until @p record leaves Queued, @p interrupter is
    /// interrupted, or @p deadline passes (AtomicWaitEnded); returns at once, Refused, where no fiber may
    /// suspend, and Abandoned when the fiber unwinds.
    void park(isoline::runtime::WaitRecord& record,
              isoline::runtime::ParkDeadline const& deadline,
              isoline::runtime::Interrupter const& interrupter) noexcept override;

    /// Wakes the store's loop, which resumes the fiber on the store's thread.
    void unpark(isoline::runtime::WaitRecord& record) noexcept override;

  private:
    Scheduler* _scheduler;
    isoline::runtime::IMonotonicClock const* _clock;
    canonical::PendingTrap* _pendingTrap;
};

/// The wait environment of a component store's core store (WaitPolicy::Suspend): a FiberWaiter, with the
/// clock and the interrupt wake of the environment the store's loop parks through (@p loop), so that a
/// suspended wait's deadline is measured on the clock the loop parks until, and an interrupt wakes the loop.
class FiberWaitEnvironment final: public isoline::runtime::IWaitEnvironment
{
  public:
    /// @param loop The environment the store's loop parks through; outlives this one.
    /// @param scheduler The store's scheduler (FiberWaiter); outlives every wait.
    /// @param pendingTrap The store's carrier of a trap crossing core frames (FiberWaiter).
    FiberWaitEnvironment(isoline::runtime::IWaitEnvironment& loop,
                         Scheduler& scheduler,
                         canonical::PendingTrap& pendingTrap) noexcept:
        _loop { &loop }, _waiter { scheduler, loop.clock(), pendingTrap }
    {
    }

    FiberWaitEnvironment(FiberWaitEnvironment const&) = delete;
    FiberWaitEnvironment(FiberWaitEnvironment&&) = delete;
    FiberWaitEnvironment& operator=(FiberWaitEnvironment const&) = delete;
    FiberWaitEnvironment& operator=(FiberWaitEnvironment&&) = delete;
    ~FiberWaitEnvironment() override = default;

    /// @return ParkTarget::Fiber: it suspends fibers, so its store's policy is WaitPolicy::Suspend.
    [[nodiscard]] isoline::runtime::ParkTarget parkTarget() const noexcept override
    {
        return isoline::runtime::ParkTarget::Fiber;
    }
    [[nodiscard]] isoline::runtime::IAtomicWaiter& waiter() noexcept override { return _waiter; }
    [[nodiscard]] isoline::runtime::IMonotonicClock const& clock() const noexcept override
    {
        return _loop->clock();
    }
    [[nodiscard]] std::shared_ptr<isoline::runtime::IInterruptWake> interruptWake() const noexcept override
    {
        return _loop->interruptWake();
    }

    /// The environment the store's loop parks through, for the host's completions.
    /// @return It.
    [[nodiscard]] isoline::runtime::IWaitEnvironment& loop() const noexcept { return *_loop; }

  private:
    isoline::runtime::IWaitEnvironment* _loop;
    FiberWaiter _waiter;
};

} // namespace isoline::component::runtime
