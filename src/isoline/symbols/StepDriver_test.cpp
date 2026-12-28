// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>

// Steps and shown frames without a guest: a table says where each stop is, and what the driver makes of it.

using namespace isoline::symbols;
namespace debug = isoline::debug;
using debug::ResumeKind;
using debug::StopReason;

namespace
{

using Frames = std::vector<LogicalFrame>;
using Lines = std::vector<SourcePosition>;

/// A line of the only file.
[[nodiscard]] SourcePosition line(uint32_t number)
{
    return { .path = "a.cpp", .line = number };
}

/// A frame that runs.
[[nodiscard]] LogicalFrame inside(std::string function, uint32_t number, uint32_t inlineDepth = 0)
{
    return { .function = std::move(function), .position = line(number), .inlineDepth = inlineDepth };
}

/// A frame of an inlined call that is about to begin.
[[nodiscard]] LogicalFrame atEntry(std::string function, uint32_t number, uint32_t inlineDepth = 1)
{
    auto frame = inside(std::move(function), number, inlineDepth);
    frame.entry = FrameEntry::AtEntry;
    return frame;
}

/// A frame in code of no line.
[[nodiscard]] LogicalFrame withoutLine(std::string function,
                                       FrameEntry entry = FrameEntry::Inside,
                                       uint32_t inlineDepth = 0)
{
    return { .function = std::move(function), .inlineDepth = inlineDepth, .entry = entry };
}

/// A source whose answers are written down. Its plans tell which function gave them.
class ScriptedSource final: public ISymbolSource
{
  public:
    /// Offsets at which no step is done.
    static constexpr auto NotDone = uint32_t { 900 };
    /// Offsets at which no source is, and no step can go on.
    static constexpr auto NoSource = uint32_t { 800 };
    /// The offset of code that the compiler made between two functions: of no line, and no step is done.
    static constexpr auto Between = uint32_t { 950 };
    /// The offset of a function of no line: a step in goes on in all of it.
    static constexpr auto Lineless = uint32_t { 960 };
    /// The body of that function.
    static constexpr auto Body = debug::OffsetRange { .begin = 3000, .end = 3001 };

    [[nodiscard]] std::optional<SourcePosition> positionOf(debug::CodeLocation const& where) override
    {
        auto const hasNone =
            where.offset / 100 == NoSource / 100 || where.offset == Between || where.offset == Lineless;
        return hasNone ? std::nullopt : std::optional { line(1) };
    }

    /// Within [1000 + line, …), or of one instruction without source.
    [[nodiscard]] StepPlan stepPlan(LogicalFrame const& frame,
                                    debug::CodeLocation const& where,
                                    ResumeKind kind) override
    {
        if (!positionOf(where).has_value())
            return { .kind = kind };
        auto const begin = 1000 + (frame.position.has_value() ? frame.position->line : 0);
        return { .kind = kind, .within = { { .begin = begin, .end = begin + 1 } } };
    }

    /// Within [2000, …) at NotDone and those behind it, or [2100, …) where the step came back; but Lineless.
    [[nodiscard]] std::optional<StepPlan> finishStep(debug::CodeLocation const& where,
                                                     ResumeKind kind,
                                                     SteppedFrame begunIn) override
    {
        if (where.offset < NotDone)
            return std::nullopt;
        if (where.offset == Lineless)
            return StepPlan { .kind = kind, .within = { Body } };
        auto const begin = begunIn == SteppedFrame::Ended ? 2100U : 2000U;
        return StepPlan { .kind = kind, .within = { { .begin = begin, .end = begin + 1 } } };
    }

    [[nodiscard]] std::vector<std::string> files() override { return {}; }
    [[nodiscard]] std::vector<std::expected<BreakpointPlaces, SymbolError>> placesOf(
        std::string_view /*path*/, std::span<uint32_t const> /*lines*/) override
    {
        return {};
    }
    [[nodiscard]] std::expected<BreakpointPlaces, SymbolError> placesOfFunction(
        std::string_view /*name*/) override
    {
        return std::unexpected { SymbolError {} };
    }
    [[nodiscard]] std::expected<std::vector<SourcePosition>, SymbolError> linesWithCode(
        std::string_view /*path*/, uint32_t /*firstLine*/, uint32_t /*lastLine*/) override
    {
        return std::unexpected { SymbolError {} };
    }
    [[nodiscard]] std::vector<LogicalFrame> stack(IStack& /*physical*/) override { return {}; }
    [[nodiscard]] std::optional<debug::OffsetRange> prologueAt(debug::CodeLocation const& /*where*/) override
    {
        return std::nullopt;
    }
    [[nodiscard]] std::vector<Scope> scopes(LogicalFrame const& /*frame*/) override { return {}; }
    [[nodiscard]] Children variables(LogicalFrame const& /*frame*/,
                                     Scope const& /*scope*/,
                                     IGuest& /*guest*/,
                                     uint64_t /*first*/,
                                     uint32_t /*count*/) override
    {
        return {};
    }
};

/// Whose code the guest stopped in.
enum class Code : uint8_t
{
    First,   ///< That of a module with a source.
    Second,  ///< That of another one.
    Foreign, ///< That of a module without a source.
    Host,    ///< None of the guest's.
};

/// The guest stops.
struct Stop
{
    StopReason reason = StopReason::Step;
    uint32_t offset = 0;
    Frames frames {};
    Lines breakpoints {};
    Code code = Code::First;
    bool answersPauseRequest = false;
    std::size_t depth = 1; ///< Of the physical stack.
};

/// What happens to a driver, and what it makes of it, as text: `in 1003` for a plan by its kind and where its
/// range begins, `in` for one instruction, else `shows` with the frames.
struct Event
{
    std::variant<Stop, ResumeKind> what;
    std::string_view result;
};

/// The program at one stop.
class ScriptedProgram final: public IPausedProgram
{
  public:
    ScriptedProgram(Stop const& stop, ISymbolSource& first, ISymbolSource& second): _stop { &stop }
    {
        if (stop.code != Code::Host)
            _code.where = debug::CodeLocation { .function = 0, .offset = stop.offset };
        if (stop.code == Code::First || stop.code == Code::Second)
            _code.source = stop.code == Code::First ? &first : &second;
    }

    [[nodiscard]] InnermostCode innermost() override { return _code; }
    [[nodiscard]] bool answersPauseRequest() override { return _stop->answersPauseRequest; }
    [[nodiscard]] std::size_t depth() override
    {
        ++depths;
        return _stop->depth;
    }
    [[nodiscard]] debug::OffsetRange innermostBody() override { return ScriptedSource::Body; }
    [[nodiscard]] std::vector<LogicalFrame> frames() override
    {
        ++stacks;
        return _stop->frames;
    }

    int stacks = 0; ///< How often the stack was asked for.
    int depths = 0; ///< How often its depth was, which may cost as much.

  private:
    Stop const* _stop;
    InnermostCode _code {};
};

/// The frames as text, the innermost first: `f:3`, or `f` without a line.
[[nodiscard]] std::string textOf(std::span<LogicalFrame const> frames)
{
    auto text = std::string {};
    for (auto const& frame: frames)
        text += std::format("{}{}{}",
                            text.empty() ? "" : " ",
                            frame.function,
                            frame.position.has_value() ? std::format(":{}", frame.position->line) : "");
    return text;
}

/// What a driver answered, as Event::result has it.
[[nodiscard]] std::string textOf(std::optional<StepPlan> const& plan, StepDriver const& driver)
{
    if (!plan.has_value())
        return std::format("shows {}", textOf(driver.shown()));
    constexpr auto Kinds = std::to_array<std::pair<ResumeKind, std::string_view>>({
        { ResumeKind::StepIn, "in" },
        { ResumeKind::StepOver, "over" },
        { ResumeKind::StepOut, "out" },
        { ResumeKind::Continue, "other" },
    });
    auto const kind =
        std::ranges::find(Kinds, plan->kind, &std::pair<ResumeKind, std::string_view>::first)->second;
    return plan->within.empty() ? std::string { kind }
                                : std::format("{} {}", kind, plan->within.front().begin);
}

/// Tells a driver of events, and checks each answer.
void play(std::span<Event const> events, StepLimits const& limits = {})
{
    auto first = ScriptedSource {};
    auto second = ScriptedSource {};
    auto driver = StepDriver { limits };
    CHECK(driver.shown().empty());
    for (auto const& [index, event]: core::views::enumerate(events))
    {
        CAPTURE(index);
        if (auto const* const kind = std::get_if<ResumeKind>(&event.what))
        {
            CHECK(textOf(driver.step(*kind), driver) == event.result);
            continue;
        }
        auto const& stop = std::get<Stop>(event.what);
        auto program = ScriptedProgram { stop, first, second };
        auto const plan = driver.stopped(program, stop.reason, stop.breakpoints);
        CHECK(textOf(plan, driver) == event.result);
        // Where a step goes on by itself nobody pays for a stack, but behind one that came back to its line.
        CHECK(program.stacks <= 1);
        CHECK((plan.has_value() || program.stacks == 1));
    }
}

constexpr auto In = ResumeKind::StepIn;
constexpr auto Over = ResumeKind::StepOver;
constexpr auto Out = ResumeKind::StepOut;

/// Events with a name.
struct Script
{
    std::string_view name;
    std::vector<Event> events;
};

/// A breakpoint on line 3 of f().
[[nodiscard]] Event begin()
{
    return { Stop {
                 .reason = StopReason::Breakpoint, .frames = { inside("f", 3) }, .breakpoints = { line(3) } },
             "shows f:3" };
}

/// A step that another reason than its end stops, where it would go on: that is shown, and no step is left.
[[nodiscard]] std::vector<Event> endedBy(StopReason reason)
{
    return { begin(),
             { Over, "over 1003" },
             { Stop { .reason = reason,
                      .offset = ScriptedSource::NotDone,
                      .frames = { inside("g", 20), inside("f", 3) } },
               "shows g:20 f:3" },
             { Stop { .offset = ScriptedSource::NotDone, .frames = { inside("g", 21) } }, "shows g:21" } };
}

[[nodiscard]] std::vector<Script> scripts()
{
    auto const about = Frames { atEntry("g", 20), inside("f", 3) };
    return {
        { "aStepGoesOnUntilItsSourceSaysItIsDone",
          { begin(),
            { Over, "over 1003" },
            { Stop { .offset = ScriptedSource::NotDone }, "over 2000" },
            { Stop { .offset = ScriptedSource::NotDone }, "over 2000" },
            { Stop { .frames = { inside("f", 4) } }, "shows f:4" },
            { Out, "out 1004" },
            { Stop { .frames = { inside("main", 9) } }, "shows main:9" } } },
        // The source is told whether the frame that the step began in ended, at every stop anew.
        { "aStepThatWentOverACallIsInItsFrame",
          { { Stop { .reason = StopReason::Pause, .frames = { inside("f", 3) }, .depth = 2 }, "shows f:3" },
            { Over, "over 1003" },
            // The step came by a deeper frame, and is back in its own.
            { Stop { .offset = ScriptedSource::NotDone, .depth = 3 }, "over 2000" },
            { Stop { .offset = ScriptedSource::NotDone, .depth = 2 }, "over 2000" },
            { Stop { .frames = { inside("f", 4) }, .depth = 2 }, "shows f:4" } } },
        // Once for each time it comes back: where it goes on from there is the next code of the frame it is
        // in.
        { "aStepThatReturnedIsInTheFrameItCameBackTo",
          { { Stop { .reason = StopReason::Pause, .frames = { inside("g", 3) }, .depth = 4 }, "shows g:3" },
            { Out, "out 1003" },
            { Stop { .offset = ScriptedSource::NotDone, .depth = 3 }, "out 2100" },
            { Stop { .offset = ScriptedSource::NotDone, .depth = 3 }, "out 2000" },
            // By way of a call that it made there.
            { Stop { .offset = ScriptedSource::NotDone, .depth = 4 }, "out 2000" },
            { Stop { .offset = ScriptedSource::NotDone, .depth = 3 }, "out 2000" },
            // Through two frames at once, as an exception takes it.
            { Stop { .offset = ScriptedSource::NotDone, .depth = 1 }, "out 2100" },
            { Stop { .offset = ScriptedSource::NotDone, .depth = 1 }, "out 2000" },
            { Stop { .frames = { inside("f", 4) }, .depth = 1 }, "shows f:4" },
            // The next step begins here.
            { Over, "over 1004" },
            { Stop { .offset = ScriptedSource::NotDone, .depth = 1 }, "over 2000" } } },
        { "aStopThatNoStepAskedForIsShown",
          { begin(),
            { Stop { .offset = ScriptedSource::NotDone, .frames = { inside("f", 4) } }, "shows f:4" } } },
        { "aBreakpointEndsAStep",
          { begin(),
            { Over, "over 1003" },
            { Stop { .reason = StopReason::Breakpoint,
                     .offset = ScriptedSource::NotDone,
                     .frames = { inside("g", 20), inside("f", 3) } },
              "shows g:20 f:3" },
            { Stop { .offset = ScriptedSource::NotDone, .frames = { inside("g", 21) } }, "shows g:21" } } },
        { "andSoDoesAPause", endedBy(StopReason::Pause) },
        { "andATrap", endedBy(StopReason::Trap) },
        { "andAThrow", endedBy(StopReason::Throw) },
        { "andTheEntryOfAnotherCall", endedBy(StopReason::Entry) },
        { "andAPauseThatItsOwnStopAnswers",
          { begin(),
            { Over, "over 1003" },
            { Stop { .offset = ScriptedSource::NotDone,
                     .frames = { inside("g", 20), inside("f", 3) },
                     .answersPauseRequest = true },
              "shows g:20 f:3" },
            { Stop { .offset = ScriptedSource::NotDone, .frames = { inside("g", 21) } }, "shows g:21" } } },
        { "alsoInAModuleWithoutSource",
          { begin(),
            { In, "in 1003" },
            { Stop { .frames = { {}, inside("f", 3) }, .code = Code::Foreign, .answersPauseRequest = true },
              "shows f:3" } } },
        { "whatIsNoStepIsGivenBackAndIsNoneAtTheNextStop",
          { begin(),
            { ResumeKind::Continue, "other" },
            { Stop { .offset = ScriptedSource::NotDone, .frames = { inside("f", 4) } }, "shows f:4" } } },
        { "aCallAboutToBeginIsHiddenAndGoneIntoWithoutRunning",
          { begin(),
            { Over, "over 1003" },
            { Stop { .frames = { atEntry("h", 30, 2), atEntry("g", 20), inside("f", 4) } }, "shows f:4" },
            { In, "shows g:20 f:4" },
            { In, "shows h:30 g:20 f:4" },
            { In, "in 1030" } } },
        { "aStepOverIsSeenFromTheFrameThatIsShown",
          { begin(),
            { Over, "over 1003" },
            { Stop { .frames = { atEntry("g", 20), inside("f", 4) } }, "shows f:4" },
            { Over, "over 1004" } } },
        { "aStepInThatComesBackToItsLineGoesIntoTheCall",
          { begin(), { In, "in 1003" }, { Stop { .frames = about }, "shows g:20 f:3" } } },
        { "aStepOverThatComesBackToItsLineDoesNot",
          { begin(), { Over, "over 1003" }, { Stop { .frames = about }, "shows f:3" } } },
        { "aStepInToAnotherLineShowsThatFirst",
          { begin(),
            { In, "in 1003" },
            { Stop { .frames = { atEntry("g", 20), inside("f", 4) } }, "shows f:4" } } },
        { "aStepInToTheSameLineOfAnotherCallShowsThatFirst",
          { begin(),
            { In, "in 1003" },
            { Stop { .frames = { atEntry("g", 20), inside("f", 3), inside("f", 3) } }, "shows f:3 f:3" } } },
        { "aCallThatBeginsWithoutALineIsGoneOnInToOne",
          { begin(),
            { In, "in 1003" },
            { Stop { .frames = { withoutLine("g", FrameEntry::AtEntry, 1), inside("f", 3) } }, "in 1000" },
            { Stop { .frames = { inside("g", 20, 1), inside("f", 3) } }, "shows g:20 f:3" } } },
        { "andSoIsOneThatAPersonGoesInto",
          { { Stop { .reason = StopReason::Pause,
                     .frames = { withoutLine("g", FrameEntry::AtEntry, 1), inside("f", 3) } },
              "shows f:3" },
            { In, "in 1000" },
            { Stop { .frames = { inside("g", 20, 1), inside("f", 3) } }, "shows g:20 f:3" } } },
        { "aStepInPassesAModuleWithoutSource",
          { begin(),
            { In, "in 1003" },
            { Stop { .code = Code::Foreign }, "in 3000" },
            { Stop { .frames = { inside("back", 50), {}, inside("f", 3) } }, "shows back:50  f:3" } } },
        { "andIsNotDoneOnTheLineThatCalledIt",
          { begin(),
            { In, "in 1003" },
            { Stop { .code = Code::Foreign }, "in 3000" },
            { Stop { .frames = { inside("f", 3) } }, "in 1003" },
            { Stop { .frames = { inside("f", 4) } }, "shows f:4" } } },
        // A source may know of a module that it has no lines, which is no more to show than no source.
        { "norBehindAFunctionThatItsSourceHasNoLinesOf",
          { begin(),
            { In, "in 1003" },
            { Stop { .offset = ScriptedSource::Lineless, .code = Code::Second }, "in 3000" },
            { Stop { .frames = { inside("f", 3) } }, "in 1003" },
            { Stop { .frames = { inside("f", 4) } }, "shows f:4" } } },
        { "norWhereACallIsAboutToBeginBehindIt",
          { begin(),
            { In, "in 1003" },
            { Stop { .code = Code::Foreign }, "in 3000" },
            { Stop { .frames = about }, "shows g:20 f:3" } } },
        { "aStepInThatPassedNothingIsDoneOnItsLine",
          { begin(), { In, "in 1003" }, { Stop { .frames = { inside("f", 3) } }, "shows f:3" } } },
        { "aStepOverOrOutEndsInAModuleWithoutSource",
          { begin(),
            { Over, "over 1003" },
            { Stop { .frames = { {} }, .code = Code::Foreign }, "shows " },
            { Out, "out" },
            { Stop { .frames = { {} }, .code = Code::Foreign }, "shows " } } },
        { "aStepGoesOnByTheSourceOfTheModuleItCameTo",
          { begin(),
            { In, "in 1003" },
            { Stop { .offset = ScriptedSource::NotDone, .code = Code::Second }, "in 2000" },
            // It looks as the frame before, but is another module's.
            { Stop { .frames = about, .code = Code::Second }, "shows f:3" } } },
        { "aStepWithoutSourceIsOfOneInstruction",
          { { Stop { .reason = StopReason::Pause, .frames = { {} }, .code = Code::Foreign }, "shows " },
            { In, "in" },
            { Stop { .frames = { {} }, .code = Code::Foreign }, "shows " },
            { Over, "over" },
            // Into code with a source it is done where that says.
            { Stop { .offset = ScriptedSource::NotDone }, "over 2000" },
            { Stop { .frames = { inside("f", 3) } }, "shows f:3" } } },
        { "alsoInAFunctionThatItsModulesSourceDoesNotKnow",
          { { Stop { .reason = StopReason::Pause, .offset = ScriptedSource::NoSource, .frames = { {} } },
              "shows " },
            { In, "in" },
            { Stop { .offset = ScriptedSource::NoSource, .frames = { {} } }, "shows " } } },
        { "codeOfNoLineInAFunctionWithSourceIsNone",
          { { Stop { .reason = StopReason::Pause, .frames = { withoutLine("f") } }, "shows f" },
            { Over, "over 1000" },
            { Stop { .offset = ScriptedSource::Between }, "over 2000" },
            { Stop { .frames = { inside("f", 4) } }, "shows f:4" } } },
        { "atATrapWithoutFramesThereIsNothingToShow",
          { { Stop { .reason = StopReason::Trap, .code = Code::Host }, "shows " },
            { In, "in" },
            { Stop { .code = Code::Host }, "shows " },
            { Over, "over" },
            { Stop { .frames = { inside("f", 3) } }, "shows f:3" } } },
    };
}

} // namespace

TEST_CASE("ShownFrames.areThoseThatRunOrThatABreakpointIsFor")
{
    auto const frames = Frames { atEntry("h", 30, 2), atEntry("g", 20), inside("f", 3), inside("main", 9) };
    struct Row
    {
        StopReason reason;
        Lines breakpoints;
        std::string_view shown;
    };
    auto const rows = std::vector<Row> {
        { StopReason::Step, {}, "f:3 main:9" },
        { StopReason::Pause, {}, "f:3 main:9" },
        { StopReason::Entry, {}, "f:3 main:9" },
        // What traps or throws is an instruction of the call.
        { StopReason::Trap, {}, "h:30 g:20 f:3 main:9" },
        { StopReason::Throw, {}, "h:30 g:20 f:3 main:9" },
        { StopReason::Breakpoint, {}, "f:3 main:9" },
        { StopReason::Breakpoint, { line(30) }, "h:30 g:20 f:3 main:9" },
        { StopReason::Breakpoint, { line(20) }, "g:20 f:3 main:9" },
        // Of several the innermost.
        { StopReason::Breakpoint, { line(3), line(20) }, "g:20 f:3 main:9" },
        // A frame that runs is not hidden by one on the line further out.
        { StopReason::Breakpoint, { line(9) }, "f:3 main:9" },
        { StopReason::Breakpoint, { line(77) }, "f:3 main:9" },
        { StopReason::Breakpoint, { { .path = "b.cpp", .line = 30 } }, "f:3 main:9" },
        // The lines are of no concern to another stop.
        { StopReason::Step, { line(30) }, "f:3 main:9" },
    };
    for (auto const& row: rows)
    {
        CAPTURE(static_cast<int>(row.reason), row.breakpoints.size());
        CHECK(textOf(shownFrames(frames, row.reason, row.breakpoints)) == row.shown);
    }
    CHECK(shownFrames({}, StopReason::Step).empty());
    // A stack always has a frame to show.
    CHECK(textOf(shownFrames(std::span { frames }.first(2), StopReason::Step)) == "g:20");
}

TEST_CASE("PausedProgram.countsThePhysicalFrames")
{
    /// A program that says of its stack no more than it must.
    class Plain final: public IPausedProgram
    {
      public:
        explicit Plain(Frames frames): _frames { std::move(frames) } {}
        [[nodiscard]] InnermostCode innermost() override { return {}; }
        [[nodiscard]] bool answersPauseRequest() override { return false; }
        [[nodiscard]] debug::OffsetRange innermostBody() override { return {}; }
        [[nodiscard]] std::vector<LogicalFrame> frames() override { return _frames; }

      private:
        Frames _frames;
    };
    CHECK(Plain { {} }.depth() == 0);
    // An inlined call is no frame of its own: coming out of it ends none.
    auto frames = Frames { inside("inlined", 5, 1), inside("f", 3), inside("main", 9) };
    frames.back().physicalFrame = 1;
    CHECK(Plain { frames }.depth() == 2);
    CHECK(Plain { { frames[1], frames[2] } }.depth() == 2);
}

TEST_CASE("StepDriver.answersEachStop")
{
    for (auto const& script: scripts())
        DYNAMIC_SECTION(script.name)
        {
            play(script.events);
        }
}

TEST_CASE("StepDriver.givesUpAStepThatComesToNoLine")
{
    auto source = ScriptedSource {};
    auto driver = StepDriver { { .turns = 3 } };
    auto const start = Stop { .reason = StopReason::Pause, .frames = { inside("f", 3) } };
    auto const nowhere = Stop { .offset = ScriptedSource::NotDone, .frames = { inside("g", 20) } };
    auto const isShown = [&](Stop const& stop) {
        auto program = ScriptedProgram { stop, source, source };
        auto const isStopShown = !driver.stopped(program, stop.reason).has_value();
        CHECK(program.depths == 1);
        return isStopShown;
    };
    REQUIRE(isShown(start));
    // Each step has all its turns.
    for (auto const kind: { In, Over })
    {
        CHECK(driver.step(kind).has_value());
        for ([[maybe_unused]] auto const turn: std::views::iota(0, 3))
        {
            CHECK_FALSE(isShown(nowhere));
            CHECK_FALSE(driver.hasGivenUp());
        }
        CHECK(isShown(nowhere));
        CHECK(driver.hasGivenUp());
        CHECK(textOf(driver.shown()) == "g:20");
    }
    // Nor do turns in a module without source begin the count anew.
    auto const foreign = Stop { .frames = { {} }, .code = Code::Foreign };
    CHECK(driver.step(In).has_value());
    CHECK_FALSE(driver.hasGivenUp());
    for (auto const* const stop: { &foreign, &nowhere, &foreign })
        CHECK_FALSE(isShown(*stop));
    CHECK(isShown(foreign));
    CHECK(driver.hasGivenUp());
}
