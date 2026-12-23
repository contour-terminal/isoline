// SPDX-License-Identifier: Apache-2.0
#include <isoline/debug/detail/Stepper.hpp>

#include <algorithm>
#include <span>

#include <isoline/debug/CodeLocation.hpp>

namespace isoline::debug::detail
{

Stepper::Stepper(StepKind kind, StepPoint const& from, std::span<OffsetRange const> within):
    _kind { kind },
    _depth { from.depth },
    _frameEnd { from.frameEnd },
    _within { within.begin(), within.end() }
{
}

StepDecision Stepper::at(StepPoint const& point) noexcept
{
    // The stepping frame is gone: it returned, or an exception unwound it.
    if (point.depth < _depth)
        return StepDecision::Stop;
    // In a callee, or in a function that has the stepping frame's place: a tail call's, or a later
    // invocation's.
    if (point.depth > _depth || _frameEnd == FrameEnd::TailCall)
        return _kind == StepKind::In ? StepDecision::Stop : StepDecision::GoOn;

    auto const goesOn = _kind == StepKind::Out || std::ranges::any_of(_within, [&](OffsetRange const& range) {
                            return range.begin <= point.offset && point.offset < range.end;
                        });
    if (!goesOn)
        return StepDecision::Stop;
    _frameEnd = point.frameEnd;
    return StepDecision::GoOn;
}

void Stepper::invocationEnded(uint32_t firstDepth) noexcept
{
    if (firstDepth > _depth)
        return;
    _depth = firstDepth;
    _frameEnd = FrameEnd::TailCall;
}

} // namespace isoline::debug::detail
