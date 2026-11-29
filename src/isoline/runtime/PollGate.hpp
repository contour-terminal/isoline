// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>

#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::runtime
{

/// The executor-local fast path of Store::poll(): the same order (observer, interrupt, step), the same
/// result and the same charge, with the step budget counted down in the executor's own variable.
///
/// The executor owns the countdown, the steps left (StoreLimits::maxSteps minus the steps taken): it
/// takes it from reload() once its invocation is open, passes it to every poll(), and writes it back
/// with commit() before anything that may poll through the store (a host call, a nested invocation,
/// Store::addException(), whose sweep polls at PollSite::Sweep), then takes it again from reload().
/// It commits once more before its invocation ends, on every path out: a return, a trap, and an
/// exception that escapes, so that Store::used(Limit::Steps) counts every step the guest took.
///
/// On an unobserved store a poll is a test of the gate's path byte, one acquire load of the interrupt
/// word (through the cached pointer: two dependent loads) and a test and decrement of the countdown.
/// On an observed store every poll goes through Store::poll() itself, so that a poll-counting test
/// exercises the store's own order, and checks first that the countdown is the store's: an executor
/// that forgot a commit or a reload fails there, where the differential tests, which observe, see it.
class PollGate
{
  public:
    /// Caches @p store's interrupt, step limit and whether an observer is attached.
    /// @param store The store; must outlive the gate.
    explicit PollGate(Store& store) noexcept:
        _store { &store },
        _interrupt { store._interrupt },
        _maxSteps { store._limits.maxSteps },
        _path { store._pollObserver != nullptr ? PollPath::ThroughStore : PollPath::Direct }
    {
    }

    PollGate(PollGate const&) = delete;
    PollGate(PollGate&&) = delete;
    PollGate& operator=(PollGate const&) = delete;
    PollGate& operator=(PollGate&&) = delete;
    ~PollGate() = default;

    /// The steps left of the outermost invocation's budget, as the store counts them.
    /// @return StoreLimits::maxSteps minus the steps taken.
    [[nodiscard]] uint64_t reload() const noexcept { return _maxSteps - _store->stepsTaken(); }

    /// Writes the countdown back to the store, as the steps taken.
    /// Precondition (checked): @p stepsLeft is at most StoreLimits::maxSteps.
    /// @param stepsLeft The steps left: reload()'s value, counted down by poll() since.
    void commit(uint64_t stepsLeft) noexcept
    {
        Require(stepsLeft <= _maxSteps);
        _store->setStepsTaken(_maxSteps - stepsLeft);
    }

    /// Polls, exactly as Store::poll() does: notifies the observer, checks the interrupt, then charges
    /// what the site's PollSiteTable row charges; at one poll, Interrupted beats StepLimitExceeded.
    ///
    /// Precondition (checked on an observed store): @p stepsLeft is reload()'s value, counted down by
    /// this gate's polls since: the executor committed and reloaded around every poll through the store.
    /// @param site Where execution polls.
    /// @param stepsLeft The countdown; decremented by a charged poll that goes on.
    /// @return Nothing to go on; Trap{Interrupted} once the store was interrupted; or
    ///         Trap{StepLimitExceeded}, no step charged, when no step is left.
    [[nodiscard]] std::expected<void, Trap> poll(PollSite site, uint64_t& stepsLeft) noexcept
    {
        // An observed store's poll and an interrupted one's go out of line (pollApart()), so that a caller
        // keeps the common case inline: a test of the path byte and of the interrupt, and the countdown.
        if (_path == PollPath::ThroughStore || _interrupt->state() == InterruptState::Interrupted)
            [[unlikely]]
        {
            // The countdown crosses the call in a local of its own: the caller's would have its address
            // taken, which keeps an interpreter's registers in memory on the common path too.
            auto countdown = stepsLeft;
            auto polled = pollApart(site, countdown);
            stepsLeft = countdown;
            return polled;
        }
        if (PollSiteTable[static_cast<std::size_t>(site)].charge == StepCharge::None)
            return {};
        if (stepsLeft == 0) [[unlikely]]
            return trap(TrapCode::StepLimitExceeded);
        --stepsLeft;
        return {};
    }

  private:
    /// poll() on an observed store, or an interrupted one, out of line (PollGate.cpp).
    [[nodiscard]] std::expected<void, Trap> pollApart(PollSite site, uint64_t& stepsLeft) noexcept;

    /// Where a poll goes.
    enum class PollPath : uint8_t
    {
        Direct,       ///< No observer: the gate checks the interrupt and counts down itself.
        ThroughStore, ///< An observer: every poll goes through Store::poll() and reloads.
    };

    Store* _store;
    Interrupter const* _interrupt;
    uint64_t _maxSteps;
    PollPath _path;
};

} // namespace isoline::runtime
