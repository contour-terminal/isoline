// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>

namespace isoline::debug::detail
{

/// Which frames a step may end in.
enum class StepKind : uint8_t
{
    In,   ///< The stepping frame, its callees and its callers.
    Over, ///< The stepping frame and its callers.
    Out,  ///< Its callers alone.
};

/// Whether the instruction at a stop replaces its frame.
enum class FrameEnd : uint8_t
{
    No,       ///< It does not.
    TailCall, ///< It is a tail call: its callee's frame takes the place, and the depth, of its own.
};

/// A stop, as stepping sees it.
struct StepPoint
{
    uint32_t depth = 0;               ///< The Wasm frames of the whole call stack.
    uint32_t offset = 0;              ///< The module offset of the instruction the newest frame is at.
    FrameEnd frameEnd = FrameEnd::No; ///< Whether that instruction replaces its frame.
};

/// Whether a step ends at a stop.
enum class StepDecision : uint8_t
{
    GoOn, ///< It does not.
    Stop, ///< It does.
};

/// Decides where one step ends, from the stops the guest passes after the one it starts at.
///
/// A step ends once its frame leaves the offsets it was given, once the frame is gone (it returned, or an
/// exception unwound it: both show as a smaller depth), and, stepping in, once a callee is entered.
///
/// The depth alone does not tell the stepping frame from another that comes to its depth later, which happens
/// in two ways: a tail call puts its callee there, which the stops say (StepPoint::frameEnd), and a host
/// function invokes the guest again after the stepping frame's invocation ended, which invocationEnded()
/// says.
class Stepper
{
  public:
    /// A step from a stop.
    /// @param kind Which frames it may end in.
    /// @param from The stop it starts at, whose frame is the stepping one.
    /// @param within For In and Over, the offsets the stepping frame goes on in, copied; empty for a step of
    ///               one instruction.
    Stepper(StepKind kind, StepPoint const& from, std::span<OffsetRange const> within);

    /// Whether the step ends at the guest's next stop.
    ///
    /// It is told every stop after the one the step started at, in order, up to the one it ends at, but those
    /// it passesOver().
    /// @param point The stop.
    /// @return Stop where the step ends.
    [[nodiscard]] StepDecision at(StepPoint const& point) noexcept;

    /// Whether the step goes on at every stop of a depth, whatever the instruction, so that at() need not be
    /// told of it: a step that is not in, in what the stepping frame called.
    /// @param depth The depth.
    /// @return Whether it does.
    [[nodiscard]] bool passesOver(uint32_t depth) const noexcept
    {
        return _kind != StepKind::In && depth > _depth;
    }

    /// Tells the step that an invocation of the guest ended, however it did, between two stops.
    ///
    /// The frames of an invocation that held the stepping frame or a caller of it are gone, so whatever comes
    /// at their depths later is called by the same host function, but calls nothing the step may end in: like
    /// a tail call's callee, it ends a step in, and the others go on to the frames below the invocation.
    /// @param firstDepth The depth the invocation's first frame had.
    void invocationEnded(uint32_t firstDepth) noexcept;

  private:
    StepKind _kind;
    uint32_t _depth;                  ///< The stepping frame's; every frame below it is a caller.
    FrameEnd _frameEnd;               ///< TailCall once a frame at that depth is not the stepping one.
    std::vector<OffsetRange> _within; ///< The offsets the stepping frame goes on in.
};

} // namespace isoline::debug::detail
