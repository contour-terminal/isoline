// SPDX-License-Identifier: Apache-2.0
#pragma once

// The unwind count every engine shares: an exception's unwinding counts the labels, catch clauses and frames
// it passes, and polls at PollSite::Unwind at every UnwindPollItems of them, in their order, the count
// starting at its throw. The reference interpreter counts them inline; the fast interpreter and the compiled
// unwinder (P5b D15) count them through UnwindItems, so that their polls cannot drift apart.

#include <cstdint>
#include <expected>

#include <isoline/runtime/PollGate.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::runtime
{

/// One unwinding's item count: what an engine passes the labels, catch clauses and frames of an exception's
/// unwinding through, in their order, from its throw on. One per unwinding: a new throw starts a new count.
class UnwindItems
{
  public:
    /// An unwinding that has passed no item yet, polling through @p gate.
    /// @param gate The executor's poll gate; must outlive the count.
    explicit UnwindItems(PollGate& gate) noexcept: _gate { &gate } {}

    /// Passes @p items more items, polling at PollSite::Unwind once for every multiple of UnwindPollItems the
    /// count reaches on the way, each poll before the next; a poll that traps ends the pass there.
    /// @param items The items passed now: labels, catch clauses or frames.
    /// @param stepsLeft The executor's countdown (PollGate::poll()); Unwind charges no step.
    /// @return Nothing to go on; the trap of the poll that ended it (Interrupted, or one an observer caused).
    [[nodiscard]] std::expected<void, Trap> pass(uint64_t items, uint64_t& stepsLeft) noexcept;

  private:
    PollGate* _gate;
    uint64_t _passed = 0;
};

} // namespace isoline::runtime
