// SPDX-License-Identifier: Apache-2.0
#pragma once

// How a loop's back edge polls (#42 item 1). Every back edge charges its step (PollSite::LoopBackEdge), in
// every mode, so that a step limit traps after the same guest code in every engine. Only the interrupt test
// may move: in Production code compiled without observer polls, a back edge that a call of a function this
// module defines dominates within its loop's body leaves the interrupt flag to that callee's entry poll,
// which every iteration that reaches the edge has run. Interrupts are asynchronous, so the stop comes at most
// one iteration later, and nothing observable changes. docs/compiler.md, "Back edges that call", states the
// rule.

#include <cstdint>

#include <isoline/compiler/ObserverPolls.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

namespace isoline::compiler::translation
{

/// Whether a call instruction guarantees that its callee's entry poll tests the interrupt flag before the
/// call returns: the column of CallFormTable that back edges read (BackEdgePolls.hpp).
enum class CalleeEntryPoll : uint8_t
{
    /// No guarantee this compile can see: a table's element or a function reference may be any function of
    /// the store (a host function among them), and a tail call leaves the loop rather than returning into it.
    Unknown,
    /// When the instruction names a function its module defines: code of this compile, whose entry polls at
    /// PollSite::FunctionEntry before anything else (pollStored), the interrupt flag included. An import is
    /// Unknown: a host function or another module's code.
    WhenDefined,
};

/// Whether every path from a loop's header to the instruction being translated has called a function whose
/// entry poll tests the interrupt flag: true only after a call at the loop's own level, outside every block,
/// if, try_table and inner loop of its body, so that nothing in the body can reach a later instruction
/// without it.
enum class LoopInterruptCover : uint8_t
{
    Uncovered, ///< No such call yet: a back edge from here tests the flag itself.
    ByCallee,  ///< Such a call came: every iteration that reaches here has run its callee's entry poll.
};

/// How a loop's back edge polls at PollSite::LoopBackEdge.
enum class BackEdgePoll : uint8_t
{
    InterruptAndCountdown, ///< poll: the interrupt flag, then the countdown, charged.
    /// poll_countdown: the countdown alone, charged; at 0 its slow path polls the store in full, so a spent
    /// budget, an interrupt and an observer are still seen in the reference's order there.
    CountdownOnly,
};

/// How a back edge polls: CountdownOnly only in Production code compiled without observer polls, whose edge a
/// call covers (LoopInterruptCover::ByCallee). Deterministic code keeps every interrupt test where the
/// reference has it, and observer-polled code keeps every poll as the scheduler sees it.
/// @param mode The compile's mode.
/// @param polls Whether the compile emits observer polls.
/// @param cover Whether a call covers the edge.
/// @return The edge's poll.
[[nodiscard]] constexpr BackEdgePoll backEdgePollOf(runtime::ExecutionMode mode,
                                                    ObserverPolls polls,
                                                    LoopInterruptCover cover) noexcept
{
    if (mode == runtime::ExecutionMode::Production && polls == ObserverPolls::Omitted
        && cover == LoopInterruptCover::ByCallee)
        return BackEdgePoll::CountdownOnly;
    return BackEdgePoll::InterruptAndCountdown;
}

} // namespace isoline::compiler::translation
