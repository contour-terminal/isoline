// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/StepDriver.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::symbols
{

using debug::ResumeKind;
using debug::StopReason;

namespace
{

    /// Whether a frame stands on one of the lines.
    [[nodiscard]] bool isOnOneOf(LogicalFrame const& frame, std::span<SourcePosition const> lines)
    {
        return frame.position.has_value()
               && std::ranges::any_of(lines, [&position = *frame.position](SourcePosition const& each) {
                      return each.path == position.path && each.line == position.line;
                  });
    }

    /// Whether two stacks have the same innermost frame, on the same line.
    [[nodiscard]] bool isSameLine(std::span<LogicalFrame const> left, std::span<LogicalFrame const> right)
    {
        return isSameFrame(left, right) && left.front().position.has_value()
               && isOnOneOf(right.front(), std::span { &*left.front().position, 1 });
    }

} // namespace

std::span<LogicalFrame const> shownFrames(std::span<LogicalFrame const> frames,
                                          StopReason reason,
                                          std::span<SourcePosition const> breakpoints)
{
    if (frames.empty() || reason == StopReason::Trap || reason == StopReason::Throw)
        return frames;
    auto first = std::ranges::find(frames, FrameEntry::Inside, &LogicalFrame::entry);
    if (reason == StopReason::Breakpoint)
        first = std::min(first, std::ranges::find_if(frames, [breakpoints](LogicalFrame const& frame) {
                             return isOnOneOf(frame, breakpoints);
                         }));
    // The outermost has begun, whatever a source says.
    return frames.subspan(std::min(static_cast<std::size_t>(first - frames.begin()), frames.size() - 1));
}

std::size_t IPausedProgram::depth()
{
    // Inlined calls share one, and are no calls.
    auto const stack = frames();
    return stack.empty() ? 0 : std::size_t { stack.back().physicalFrame } + 1;
}

std::optional<StepPlan> StepDriver::stopped(IPausedProgram& program,
                                            StopReason reason,
                                            std::span<SourcePosition const> breakpoints)
{
    auto const code = program.innermost();
    _depth = program.depth();
    // Whatever stops the guest beside the step ends it, and so does whoever asked for a pause.
    auto step = std::exchange(_step, std::nullopt);
    if (reason != StopReason::Step || program.answersPauseRequest())
        step.reset();
    _hasGivenUp = false;
    if (step.has_value())
    {
        // This notes in the step what it passed, so before goOn() keeps it.
        auto behind = planBehind(*step, program, code, _depth);
        if (auto plan = goOn(*step, std::move(behind)))
            return plan;
    }

    auto const before = std::exchange(_frames, program.frames());
    auto const shownBefore = std::span { before }.subspan(std::exchange(_hidden, 0));
    auto const* const sourceBefore = std::exchange(_code, code).source;
    _hidden = _frames.size() - shownFrames(_frames, reason, breakpoints).size();
    if (_hasGivenUp || !step.has_value() || step->kind != ResumeKind::StepIn || code.source != sourceBefore
        || !isSameLine(shownBefore, shown()))
        return std::nullopt;
    // A step in that came back to its line is to go into the call that is about to begin, or, behind code
    // that has nothing to show, to the next line.
    if (_hidden > 0)
        return showOneMore(*step);
    if (step->passed == Passed::Nothing || code.source == nullptr || !code.where.has_value())
        return std::nullopt;
    return goOn(*step, code.source->stepPlan(shown().front(), *code.where, step->kind));
}

std::optional<StepPlan> StepDriver::step(ResumeKind kind)
{
    _hasGivenUp = false;
    _step.reset();
    if (kind != ResumeKind::StepIn && kind != ResumeKind::StepOver && kind != ResumeKind::StepOut)
        return StepPlan { .kind = kind };
    auto step = Step { .kind = kind, .depth = _depth };
    if (kind == ResumeKind::StepIn && _hidden > 0)
        return showOneMore(step);
    auto plan = StepPlan { .kind = kind };
    if (!shown().empty() && _code.source != nullptr && _code.where.has_value())
        plan = _code.source->stepPlan(shown().front(), *_code.where, kind);
    // Code of no line has a source all the same, if there is a range to go on within.
    auto const hasPosition = !shown().empty() && shown().front().position.has_value();
    step.begun = hasPosition || !plan.within.empty() ? Begun::InSource : Begun::WithoutSource;
    _step = step;
    return plan;
}

std::optional<StepPlan> StepDriver::planBehind(Step& step,
                                               IPausedProgram& program,
                                               InnermostCode const& code,
                                               std::size_t depth)
{
    if (!code.where.has_value())
        return std::nullopt;
    // From code without source to code without source it is of one instruction.
    if (step.begun == Begun::WithoutSource
        && (code.source == nullptr || !code.source->positionOf(*code.where).has_value()))
        return std::nullopt;
    if (code.source != nullptr)
    {
        // Against the frame the step is in: the one it began in, and once that ended the one it came back to.
        // Only the first stop there is one behind a call that returned. Whatever stops the step later, it
        // came to by running on, and that is the calling code's own next statement.
        auto const frame = depth < step.depth ? SteppedFrame::Ended : SteppedFrame::Stands;
        step.depth = std::min(step.depth, depth);
        auto plan = code.source->finishStep(*code.where, step.kind, frame);
        // To go on in all of a function says that nothing of it is to show: as good as no source.
        if (plan.has_value() && plan->kind == ResumeKind::StepIn
            && std::ranges::equal(plan->within, std::array { program.innermostBody() }))
            step.passed = Passed::ForeignCode;
        return plan;
    }
    if (step.kind != ResumeKind::StepIn)
        return std::nullopt;
    step.passed = Passed::ForeignCode;
    return StepPlan { .kind = step.kind, .within = { program.innermostBody() } };
}

std::optional<StepPlan> StepDriver::goOn(Step step, std::optional<StepPlan> plan)
{
    if (!plan.has_value())
        return std::nullopt;
    if (step.turns >= _limits.turns)
    {
        _hasGivenUp = true;
        return std::nullopt;
    }
    ++step.turns;
    _step = step;
    return plan;
}

std::optional<StepPlan> StepDriver::showOneMore(Step const& step)
{
    --_hidden;
    auto const& frame = shown().front();
    if (frame.position.has_value() || _code.source == nullptr || !_code.where.has_value())
        return std::nullopt;
    return goOn(step, _code.source->stepPlan(frame, *_code.where, step.kind));
}

} // namespace isoline::symbols
