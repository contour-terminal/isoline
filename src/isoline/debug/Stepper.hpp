// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>

namespace isoline::debug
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
    /// It is told every stop after the one the step started at, in order, up to the one it ends at.
    /// @param point The stop.
    /// @return Stop where the step ends.
    [[nodiscard]] StepDecision at(StepPoint const& point) noexcept;

  private:
    StepKind _kind;
    uint32_t _depth;                  ///< The stepping frame's.
    FrameEnd _frameEnd;               ///< TailCall once the stepping frame has been replaced.
    std::vector<OffsetRange> _within; ///< The offsets the stepping frame goes on in.
};

} // namespace isoline::debug
