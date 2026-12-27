// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::symbols
{

/// The frames to show a person at a stop: all but those of inlined calls that are only about to begin
/// (LogicalFrame::entry). StepDriver shows more of them for a step in.
/// @param frames The stack, as ISymbolSource::stack() gave it.
/// @param reason Why the guest stopped. At a debug::StopReason::Trap and a debug::StopReason::Throw all are
///               shown, as it is the instruction there that traps or throws: the call has begun.
/// @param breakpoints At a debug::StopReason::Breakpoint, the lines that the breakpoints there were set for
///                    (BreakpointPlace::position): the frames down to the innermost on one of them are shown.
/// @return The frames, the innermost first: the end of @p frames, and empty only if that is.
[[nodiscard]] std::span<LogicalFrame const> shownFrames(std::span<LogicalFrame const> frames,
                                                        debug::StopReason reason,
                                                        std::span<SourcePosition const> breakpoints = {});

/// Where the guest stands at a stop, and what knows the source there.
struct InnermostCode
{
    std::optional<debug::CodeLocation> where {}; ///< Nothing where no function of the guest is the innermost.
    ISymbolSource* source = nullptr;             ///< The source of its module; null if it has none.
};

/// A stopped program, of one module or several, as a StepDriver reads it. PausedProgram is that of a paused
/// guest.
class IPausedProgram
{
  public:
    IPausedProgram() = default;
    IPausedProgram(IPausedProgram const&) = delete;
    IPausedProgram& operator=(IPausedProgram const&) = delete;
    IPausedProgram(IPausedProgram&&) = delete;
    IPausedProgram& operator=(IPausedProgram&&) = delete;
    virtual ~IPausedProgram() = default;

    /// Where the guest stands.
    /// @return The place, and the source of its module.
    [[nodiscard]] virtual InnermostCode innermost() = 0;

    /// Whether this stop answers a request to pause (debug::PausedGuest::answersPauseRequest()). A step ends
    /// there, or the person who asked would wait for a stop that never comes.
    ///
    /// A client that also calls debug::Debugger::requestPause() for reasons of its own, such as a server that
    /// parks the guest to set a breakpoint, answers here for a person's pause alone, or a step ends early.
    /// PausedProgram knows of no reasons and answers for each: such a client gives the driver an
    /// IPausedProgram of its own, which passes the other questions on to a PausedProgram.
    /// @return Whether it does.
    [[nodiscard]] virtual bool answersPauseRequest() = 0;

    /// The body of the function the guest stands in, asked for where a step in stops in code that may have
    /// nothing to show.
    /// @return Its range.
    [[nodiscard]] virtual debug::OffsetRange innermostBody() = 0;

    /// How many physical frames the call stack of the stopped thread has, over all modules and with those of
    /// host functions. It is asked for at every stop. A driver only compares the numbers of two stops of one
    /// step, to tell whether a frame has ended: an inlined call is none.
    /// @return Their number. This one counts by frames(), and so costs a whole call stack at every stop: a
    ///         client that can count them by itself overrides it, as PausedProgram does.
    [[nodiscard]] virtual std::size_t depth();

    /// The call stack as the sources have it, over all modules. It may cost much more than the others, and
    /// is asked for only at a stop to show.
    /// @return The frames, the innermost first, as ISymbolSource::stack() gives them.
    [[nodiscard]] virtual std::vector<LogicalFrame> frames() = 0;
};

/// What a StepDriver may do.
struct StepLimits
{
    /// How often a step goes on by itself before it is given up: a guest may never come to a line.
    std::size_t turns = 10'000;
};

/// Steps through a program by the lines of its source, and tells which frames to show: what
/// ISymbolSource::stepPlan(), ISymbolSource::finishStep() and LogicalFrame::entry ask of a client.
///
/// A debugger's client keeps one for each thread of the guest, and asks it in debug::IDebugHandler::onStop():
///
///     auto program = PausedProgram { guest, modules };
///     if (auto plan = driver.stopped(program, guest.reason(), lines))
///         return *std::move(plan); // Nothing to show yet.
///     for (;;)
///     {
///         show(driver.shown());
///         if (auto plan = driver.step(askThePerson()))
///             return *std::move(plan);
///         // The guest does not run: the step went into a call that is about to begin.
///     }
///
/// A stop that the client does not show, such as at a breakpoint whose condition does not hold, it answers
/// with debug::ResumeKind::Proceed and without asking: the step in progress goes on. Any other way to go on,
/// such as a step of one instruction, the client answers by itself, too.
///
/// **Pausing.** A stop that answers a debug::Debugger::requestPause() is always one to show, though its
/// reason may be the end of a step that would go on: debug::PausedGuest::answersPauseRequest() tells the
/// client.
///
/// **Modules.** A step ends in whatever module it comes to, by the rules of that module's source. A step in
/// passes functions of a module without one, and ends in what they call, or behind them on the next line. Any
/// other step ends there. A step that begins without source is of one instruction, or out.
///
/// Between two stops it keeps the frames last shown, and of the program nothing but a pointer to a source:
/// the sources outlive every call of step().
///
/// **Threads.** One at a time.
class StepDriver
{
  public:
    /// @param limits What it may do.
    explicit StepDriver(StepLimits const& limits = {}) noexcept: _limits { limits } {}

    /// The guest stopped.
    /// @param program The program at this stop, which is not kept.
    /// @param reason Why it stopped (debug::PausedGuest::reason()).
    /// @param breakpoints As for shownFrames().
    /// @return How to go on, as the step in progress is not done; else nothing: the stop is one to show, with
    ///         shown(), and no step is in progress any more.
    [[nodiscard]] std::optional<StepPlan> stopped(IPausedProgram& program,
                                                  debug::StopReason reason,
                                                  std::span<SourcePosition const> breakpoints = {});

    /// The person asks for a step, at a stop that is shown.
    /// @param kind StepIn, StepOver or StepOut. Any other is given back as it is, and is no step.
    /// @return How the guest goes on; nothing if it does not run, as the step went into a call that is about
    ///         to begin: shown() has one frame more.
    [[nodiscard]] std::optional<StepPlan> step(debug::ResumeKind kind);

    /// The stack at the last stop shown, without the frames that are hidden there.
    /// @return The frames, the innermost first, until the next stopped() or step(); empty before the first
    ///         stop, and at a trap that left no frame.
    [[nodiscard]] std::span<LogicalFrame const> shown() const noexcept
    {
        return std::span { _frames }.subspan(_hidden);
    }

    /// Whether the stop is shown because the step came to no line within StepLimits::turns: a loop in code
    /// that has nothing to show, mostly. A person sees the frame as it is there: without a line, and in a
    /// module without a source without a name, too. What helps is a step out, to the caller: a further step
    /// in or over is of one instruction in such a module.
    /// @return Whether it is, until the next stopped() or step().
    [[nodiscard]] bool hasGivenUp() const noexcept { return _hasGivenUp; }

  private:
    /// Whether a step began at code that has a source.
    enum class Begun : uint8_t
    {
        WithoutSource,
        InSource,
    };

    /// Whether a step in passed a function that has nothing to show, of a module without source or not.
    enum class Passed : uint8_t
    {
        Nothing,
        ForeignCode,
    };

    /// A step in progress.
    struct Step
    {
        debug::ResumeKind kind {}; ///< What the person asked for.
        Begun begun = Begun::InSource;
        Passed passed = Passed::Nothing;
        /// IPausedProgram::depth() where the person asked for it, or in the frame it has come back to since.
        std::size_t depth = 0;
        std::size_t turns = 0; ///< How often it went on by itself.
    };

    /// How a step goes on from where it stopped, before the stack is looked at.
    /// @param step The step, which is told what it passed.
    /// @param program The stopped program.
    /// @param code Where it stands.
    /// @param depth Its IPausedProgram::depth(), which may cost a whole call stack.
    [[nodiscard]] static std::optional<StepPlan> planBehind(Step& step,
                                                            IPausedProgram& program,
                                                            InnermostCode const& code,
                                                            std::size_t depth);

    /// Goes on with a step by itself, unless it did so too often.
    [[nodiscard]] std::optional<StepPlan> goOn(Step step, std::optional<StepPlan> plan);

    /// Shows one more of the hidden frames, or goes on if that has nothing to show.
    [[nodiscard]] std::optional<StepPlan> showOneMore(Step const& step);

    StepLimits _limits;
    std::size_t _depth = 0;               ///< IPausedProgram::depth() at the last stop.
    std::vector<LogicalFrame> _frames {}; ///< At the last stop shown.
    std::size_t _hidden = 0;              ///< How many of them are not shown.
    InnermostCode _code {};               ///< Where the guest stood there.
    std::optional<Step> _step {};
    bool _hasGivenUp = false;
};

} // namespace isoline::symbols
