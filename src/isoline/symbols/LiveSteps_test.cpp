// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/LiveGuest.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/SourceText.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

// Steps through debug guests that run: what a person sees who steps line by line.

using namespace isoline::symbols;
using testing::lineWith;
namespace debug = isoline::debug;
using debug::ResumeKind;

namespace
{

using Texts = std::vector<std::string>;

/// Steps as it is told, and writes down what is shown.
class Walker
{
  public:
    Walker(testing::LiveGuest& guest, SourcePosition breakpoint, std::vector<ResumeKind> steps):
        _guest { &guest }, _breakpoint { std::move(breakpoint) }, _steps { std::move(steps) }
    {
    }

    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest)
    {
        // The breakpoint may be met again after the last step.
        if (_isDone)
            return {};
        auto program = _guest->program(guest);
        if (auto resume = _driver.stopped(program, guest.reason(), std::span { &_breakpoint, 1 }))
            return *std::move(resume);
        show();
        while (seen.size() <= _steps.size())
        {
            if (auto resume = _driver.step(_steps[seen.size() - 1]))
                return *std::move(resume);
            show();
        }
        _isDone = true;
        return {};
    }

    [[nodiscard]] bool hasGivenUp() const noexcept { return _driver.hasGivenUp(); }

    Texts seen {}; ///< The stops: how many frames are shown, the innermost one's function and line.

  private:
    void show()
    {
        auto const& frame = _driver.shown().front();
        // Nothing here is told apart by a namespace without a name.
        constexpr auto Nameless = std::string_view { "(anonymous namespace)::" };
        auto const function = std::string_view { frame.function }.substr(
            frame.function.starts_with(Nameless) ? Nameless.size() : 0);
        seen.push_back(std::format("{} {}: {}", _driver.shown().size(), function, testing::lineOf(frame)));
    }

    StepDriver _driver;
    testing::LiveGuest* _guest;
    SourcePosition _breakpoint; ///< The line that the only breakpoint was set for.
    std::vector<ResumeKind> _steps;
    bool _isDone = false;
};

/// Where a line or a function gets a breakpoint.
enum class Places : uint8_t
{
    First, ///< At the first place alone: what stops the guest after it are the steps.
    /// Also wherever code of the line begins again in the same function, as one who sets it at the
    /// instruction would: the line has no place there.
    EveryPiece,
};

/// Where a walk begins.
struct Start
{
    std::string_view function {}; ///< The name of a function,
    std::string_view line {};     ///< or else what stands in a line.
    Places places = Places::First;
};

/// Runs a guest up to a breakpoint and steps from there.
/// @param name The guest.
/// @param source The file its functions are in.
/// @param start Where the breakpoint is.
/// @param steps The steps.
/// @return What a person sees at each stop.
[[nodiscard]] Texts walked(std::string_view name,
                           std::string_view source,
                           Start const& start,
                           std::vector<ResumeKind> steps)
{
    auto guest = testing::LiveGuest { name };
    auto const places = start.function.empty() ? testing::placesOf(guest.symbols(),
                                                                   std::format("/guest/{}", source),
                                                                   lineWith(source, start.line))
                                               : guest.symbols().placesOfFunction(start.function);
    REQUIRE(places.has_value());
    auto walker = Walker { guest, places->places.front().position, std::move(steps) };
    guest.onStopped = [&walker](debug::PausedGuest& paused) {
        return walker.onStop(paused);
    };
    auto const& first = places->places.front();
    REQUIRE(guest.debugger().setBreakpoint(guest.module(), first.location).has_value());
    if (start.places == Places::EveryPiece)
    {
        auto const map = testing::guestMap(name);
        auto isBefore = true;
        for (auto const offset: map.codeOf(first.location.function).value().get().instructionOffsets)
        {
            auto const where = debug::CodeLocation { .function = first.location.function, .offset = offset };
            auto const position = guest.symbols().positionOf(where);
            auto const isOfLine = position.has_value() && position->path == first.position.path
                                  && position->line == first.position.line;
            if (isOfLine && !isBefore && offset > first.location.offset)
                REQUIRE(guest.debugger().setBreakpoint(guest.module(), where).has_value());
            isBefore = isOfLine;
        }
    }
    CHECK(guest.run() > 0);
    CHECK_FALSE(walker.hasGivenUp());
    return std::move(walker.seen);
}

constexpr auto In = ResumeKind::StepIn;
constexpr auto Over = ResumeKind::StepOver;
constexpr auto Out = ResumeKind::StepOut;

/// A walk through a guest, and what a person who takes it sees at each stop, the first included: how many
/// frames there are, the innermost function and its line.
struct Walk
{
    std::string_view name;
    std::string_view guest;
    std::string_view source;
    Start start;
    std::vector<ResumeKind> steps;
    Texts seen;
};

[[nodiscard]] std::vector<Walk> walks()
{
    return {
        // The second call is in a block behind the first.
        { "overInlinedCallsWithoutOptimisation",
          "blocks-o0-v5",
          "blocks.cpp",
          { .function = "inABlock" },
          std::vector(5, Over),
          { "2 inABlock: int result = first(value);",
            "2 inABlock: if (result > 0)",
            "2 inABlock: int const more = second(result);",
            "2 inABlock: result += more;",
            "2 inABlock: return result;",
            "1 run: if (inABlock(source) != 12)" } },
        { "overInlinedCallsOfOptimisedCode",
          "blocks-o2-v5",
          "blocks.cpp",
          { .function = "inABlock" },
          std::vector(5, Over),
          { "2 inABlock: int result = first(value);",
            "2 inABlock: if (result > 0)",
            "2 inABlock: int const more = second(result);",
            "2 inABlock: result += more;",
            "2 inABlock: return result;",
            "1 run: if (inABlock(source) != 12)" } },
        { "intoInlinedCallsWithoutOptimisation",
          "blocks-o0-v5",
          "blocks.cpp",
          { .function = "inABlock" },
          std::vector(11, In),
          { "2 inABlock: int result = first(value);",
            "3 first: sink = value;",
            "3 first: return value + 1;",
            "2 inABlock: int result = first(value);",
            "2 inABlock: if (result > 0)",
            "2 inABlock: int const more = second(result);",
            "3 second: sink = value * 2;",
            "3 second: return value + 2;",
            "2 inABlock: int const more = second(result);",
            "2 inABlock: result += more;",
            "2 inABlock: return result;",
            "1 run: if (inABlock(source) != 12)" } },
        { "intoInlinedCallsOfOptimisedCode",
          "blocks-o2-v5",
          "blocks.cpp",
          { .function = "inABlock" },
          std::vector(8, In),
          { "2 inABlock: int result = first(value);",
            "3 first: sink = value;",
            "3 first: return value + 1;",
            "3 first: sink = value;",
            "2 inABlock: if (result > 0)",
            "2 inABlock: int const more = second(result);",
            "3 second: sink = value * 2;",
            "3 second: return value + 2;",
            "2 inABlock: result += more;" } },
        { "overLinesThatAreNothingButACallWithoutOptimisation",
          "blocks-o0-v5",
          "blocks.cpp",
          { .function = "inARow" },
          std::vector(4, Over),
          { "2 inARow: put(1);",
            "2 inARow: put(2);",
            "2 inARow: put(value);",
            "2 inARow: return value;",
            "1 run: if (inARow(3) != 3)" } },
        { "overLinesThatAreNothingButACall",
          "blocks-o2-v5",
          "blocks.cpp",
          { .function = "inARow" },
          std::vector(4, Over),
          { "2 inARow: put(1);",
            "2 inARow: put(2);",
            "2 inARow: put(value);",
            "2 inARow: return value;",
            "1 run: if (inALoop(2) != 2)" } },
        { "inAndOutOfLinesThatAreNothingButACall",
          "blocks-o2-v5",
          "blocks.cpp",
          { .function = "inARow" },
          { In, Out, In, Out, In, Over },
          { "2 inARow: put(1);",
            "3 put: sink = value;",
            "2 inARow: put(2);",
            "3 put: sink = value;",
            "2 inARow: put(value);",
            "3 put: sink = value;",
            "2 inARow: return value;" } },
        { "fromAnInlinedFunctionToTheNextCallOfIt",
          "blocks-o2-v5",
          "blocks.cpp",
          { .function = "put" },
          std::vector(2, Over),
          { "3 put: sink = value;", "2 inARow: put(2);", "2 inARow: put(value);" } },
        { "roundALoopWithoutOptimisation",
          "blocks-o0-v5",
          "blocks.cpp",
          { .line = "for (int index" },
          std::vector(5, Over),
          { "2 inALoop: for (int index = 0; index < count; ++index)",
            "2 inALoop: put(source);",
            "2 inALoop: for (int index = 0; index < count; ++index)",
            "2 inALoop: put(source);",
            "2 inALoop: for (int index = 0; index < count; ++index)",
            "2 inALoop: return count;" } },
        // Behind the first call the optimiser put code of the line `while`, which is not what runs next.
        { "fromAReturnToTheNextStatement",
          "blocks-o2-v5",
          "blocks.cpp",
          { .function = "behindCalls" },
          { In, Out, Over, Over, Over, Over, Over, Over, In, Over, Over },
          { "2 behindCalls: nothing();",
            "3 nothing: sink = 0;",
            "2 behindCalls: sink = count;",
            "2 behindCalls: --count;",
            "2 behindCalls: } while (count > source);",
            "2 behindCalls: sink = count;",
            "2 behindCalls: --count;",
            "2 behindCalls: } while (count > source);",
            "2 behindCalls: nothing();",
            "3 nothing: sink = 0;",
            "3 nothing: }",
            "2 behindCalls: return count;" } },
        // Behind the call of `keep` stands a piece of the constructor that is inlined before it.
        { "outOfACallBeforeAPieceOfAnInlinedOne",
          "blocks-o2-v5",
          "blocks.cpp",
          { .line = "keep(&filled)" },
          { In, Out },
          { "2 behindAPiece: keep(&filled);",
            R"(3 keep: __asm__ volatile("nop" : : "r"(address) : "memory");)",
            "2 behindAPiece: int volatile one = 1;" } },
        { "overTheEndOfACallBeforeAPieceOfAnInlinedOne",
          "blocks-o2-v5",
          "blocks.cpp",
          { .line = "keep(&filled)" },
          { In, Over, Over, Over },
          { "2 behindAPiece: keep(&filled);",
            R"(3 keep: __asm__ volatile("nop" : : "r"(address) : "memory");)",
            "3 keep: sink = 0;",
            "3 keep: }",
            "2 behindAPiece: int volatile one = 1;" } },
        // A breakpoint there stops the step.
        { "outOfACallBeforeAPieceWithABreakpoint",
          "blocks-o2-v5",
          "blocks.cpp",
          { .line = "int part = 1;", .places = Places::EveryPiece },
          { Out, In, Out },
          { "3 Filled::Filled: int part = 1;",
            "2 behindAPiece: keep(&filled);",
            R"(3 keep: __asm__ volatile("nop" : : "r"(address) : "memory");)",
            "3 Filled::Filled: int part = 1;" } },
        // From the second turn on nothing tells where the inlined calls begin. A step over in `link` goes
        // over
        // the call of `note`, and leaves out no line of `link` behind it.
        { "overTheTurnsOfAnUnrolledLoop",
          "blocks-o2-v5",
          "blocks.cpp",
          { .line = "note(value * 2);" },
          { In, In, In, Over, Over, Over, Over, Over, Over, Over, Over },
          { "3 obtain: note(value * 2);",
            "4 note: sink = value;",
            "4 note: }",
            "3 link: source = value;",
            "3 link: sink = value + 1;",
            "3 link: source = value;",
            "3 link: sink = value + 1;",
            "3 link: source = value;",
            "3 link: sink = value + 1;",
            "3 link: source = value;",
            "3 link: sink = value + 1;",
            "2 unrolled: return count;" } },
        // Out of `note` the step ends in the code that called it, behind the next turn's.
        { "outOfACallInAnUnrolledLoop",
          "blocks-o2-v5",
          "blocks.cpp",
          { .line = "note(value * 2);" },
          { In, Out, Out },
          { "3 obtain: note(value * 2);",
            "4 note: sink = value;",
            "3 obtain: note(value * 2);",
            "2 unrolled: return count;" } },
        // A step in shows every statement.
        { "inFromACallBeforeAPieceOfAnInlinedOne",
          "blocks-o2-v5",
          "blocks.cpp",
          { .line = "keep(&filled)" },
          { In, In, In, In, In },
          { "2 behindAPiece: keep(&filled);",
            R"(3 keep: __asm__ volatile("nop" : : "r"(address) : "memory");)",
            "3 keep: sink = 0;",
            "3 keep: }",
            "3 Filled::Filled: int part = 1;",
            "2 behindAPiece: int volatile one = 1;" } },
        // The optimiser put the lines of `innermost` in another order.
        { "downOneInlinedCallAtATime",
          "inlined-o2-v5",
          "inlined.cpp",
          { .function = "outer" },
          std::vector(9, In),
          { "2 outer: int const first = middle(argument);",
            "3 middle: int const inner = innermost(shifted);",
            "4 innermost: sink = tripled;",
            "4 innermost: int const tripled = value * 3;",
            "4 innermost: sink = tripled;",
            "4 innermost: return tripled + 1;",
            "3 middle: sink = inner;",
            "4 innermost: sink = tripled;",
            "2 outer: sink = first;",
            "2 outer: return first + argument;" } },
        { "overAnInlinedCallThreeDeep",
          "inlined-o2-v5",
          "inlined.cpp",
          { .function = "outer" },
          std::vector(4, Over),
          { "2 outer: int const first = middle(argument);",
            "2 outer: sink = first;",
            "2 outer: return first + argument;",
            "1 run: if (outer(source) != 321)",
            "1 run: if (looped(3) != 12)" } },
        { "overInAnInlinedCall",
          "inlined-o2-v5",
          "inlined.cpp",
          { .line = "// stop: innermost" },
          std::vector(7, Over),
          { "4 innermost: sink = tripled;",
            "4 innermost: int const tripled = value * 3;",
            "4 innermost: sink = tripled;",
            "4 innermost: return tripled + 1;",
            "3 middle: sink = inner;",
            "2 outer: sink = first;",
            "2 outer: return first + argument;",
            "1 run: if (outer(source) != 321)" } },
        { "outOfInlinedCalls",
          "inlined-o2-v5",
          "inlined.cpp",
          { .line = "// stop: innermost" },
          { Out, Out, Out, Over },
          { "4 innermost: sink = tripled;",
            "3 middle: sink = inner;",
            "2 outer: sink = first;",
            "1 run: if (outer(source) != 321)",
            "1 run: if (looped(3) != 12)" } },
        { "roundALoop",
          "inlined-o2-v5",
          "inlined.cpp",
          { .line = "// stop: looped" },
          std::vector(9, Over),
          { "2 looped: sink = sum;",
            "2 looped: for (int index = 0; index < count; ++index)",
            "2 looped: sum += innermost(index);",
            "2 looped: sink = sum;",
            "2 looped: for (int index = 0; index < count; ++index)",
            "2 looped: sum += innermost(index);",
            "2 looped: sink = sum;",
            "2 looped: for (int index = 0; index < count; ++index)",
            "2 looped: return sum;",
            "1 run: if (looped(3) != 12)" } },
        { "overTwoInlinedCallsOnOneLine",
          "inlined-o2-v5",
          "inlined.cpp",
          { .function = "twoCalls" },
          std::vector(2, Over),
          { "2 twoCalls: int const both = innermost(value) + innermost(value + 10);",
            "2 twoCalls: sink = both;",
            "2 twoCalls: return both;" } },
        { "intoTwoInlinedCallsOnOneLine",
          "inlined-o2-v5",
          "inlined.cpp",
          { .function = "twoCalls" },
          { In, Out, In, Out, Over },
          { "2 twoCalls: int const both = innermost(value) + innermost(value + 10);",
            "3 innermost: sink = tripled;",
            "2 twoCalls: int const both = innermost(value) + innermost(value + 10);",
            "3 innermost: int const tripled = value * 3;",
            "2 twoCalls: int const both = innermost(value) + innermost(value + 10);",
            "2 twoCalls: sink = both;" } },
        { "overInstancesOfATemplate",
          "inlined-o2-v5",
          "inlined.cpp",
          { .function = "templates" },
          std::vector(3, Over),
          { "2 templates: int const narrow = scaled(value);",
            "2 templates: long long const wide = scaled(static_cast<long long>(value) << 32);",
            "2 templates: return wide + narrow;",
            "1 run: if (templates(2) != (10LL << 32) + 10)" } },
        // What adjusts `this` for the function of the virtual base is code of no line.
        { "intoAVirtualFunctionOfAVirtualBase",
          "shapes-o0-v4",
          "shapes.cpp",
          { .line = "animal.noise() == 1106" },
          { In, Over, Over },
          { "2 structures: EXPECT(animal.legs == 4 && animal.noise() == 1106);",
            "4 Duck::noise: return legs + fins + steps + feathers;",
            "2 structures: EXPECT(animal.legs == 4 && animal.noise() == 1106);",
            "2 structures: EXPECT(tagged.first == 1 && tagged.second == 2 && tagged.tag == 1);" } },
        { "outOfAVirtualFunctionOfAVirtualBase",
          "shapes-o0-v5",
          "shapes.cpp",
          { .line = "animal.noise() == 1106" },
          { In, Out },
          { "2 structures: EXPECT(animal.legs == 4 && animal.noise() == 1106);",
            "4 Duck::noise: return legs + fins + steps + feathers;",
            "2 structures: EXPECT(animal.legs == 4 && animal.noise() == 1106);" } },
        // The step from the middle of the line, behind the first call, comes to the second.
        { "intoAndOutOfFunctions",
          "shapes-o0-v4",
          "shapes.cpp",
          { .line = "EXPECT(Point::count == 2 && point" },
          { In, Out, In, Out, Over },
          { "2 structures: EXPECT(Point::count == 2 && point.length(3) == 65 && point.length() == 10);",
            "3 geometry::Point::length: int const doubled = x * 2;",
            "2 structures: EXPECT(Point::count == 2 && point.length(3) == 65 && point.length() == 10);",
            "3 geometry::Point::length: return x;",
            "2 structures: EXPECT(Point::count == 2 && point.length(3) == 65 && point.length() == 10);",
            "2 structures: EXPECT(geometry::weighted(point, 4) == 40);" } },
        { "fromTheLastLineOfAFunctionToItsCaller",
          "shapes-o0-v4",
          "shapes.cpp",
          { .line = "// stop: calls" },
          { In, Over, Over, Over, Over },
          { "2 calls: EXPECT(sumOf(triple, 2) == 642);",
            "3 sumOf: int const sum = triple.first + triple.second + triple.third;",
            "3 sumOf: return sum * factor;",
            "2 calls: EXPECT(sumOf(triple, 2) == 642);",
            "2 calls: EXPECT(built.total() == 18);",
            "2 calls: return 0;" } },
        { "intoAConstructor",
          "shapes-o0-v4",
          "shapes.cpp",
          { .line = "Built built { 6 }" },
          { In, Over, Over, Over, Over },
          { "2 calls: Built built { 6 };",
            "3 Built::Built: explicit Built(int value): first { value }",
            "3 Built::Built: int second = 0;",
            "3 Built::Built: int const doubled = value * 2;",
            "3 Built::Built: second = doubled;",
            "3 Built::Built: }" } },
        // The handler is in the caller: a step that the exception ends is shown there.
        { "overALineThatThrowsO0",
          "catching-o0-v5",
          "catching.cpp",
          { .line = "result = leave(value);" },
          { In, Over, Over, Over, Over, Over },
          { "2 guarded: result = leave(value);",
            "3 leave: sink = value;",
            "3 leave: if (value > 3)",
            "3 leave: __builtin_wasm_throw(0, nullptr);",
            "2 guarded: }",
            "2 guarded: sink = 7;",
            "2 guarded: result = sink;" } },
        { "overALineThatThrowsO2",
          "catching-o2-v5",
          "catching.cpp",
          { .line = "result = leave(value);" },
          { In, Over, Over, Over, Over, Over },
          { "2 guarded: result = leave(value);",
            "3 leave: sink = value;",
            "3 leave: if (value > 3)",
            "2 guarded: }",
            "2 guarded: sink = 7;",
            "2 guarded: result = sink;",
            "2 guarded: return result + value;" } },
        { "outOfAFunctionThatThrowsO0",
          "catching-o0-v5",
          "catching.cpp",
          { .line = "result = leave(value);" },
          { In, Out, Over },
          { "2 guarded: result = leave(value);",
            "3 leave: sink = value;",
            "2 guarded: }",
            "2 guarded: sink = 7;" } },
        { "outOfAFunctionThatThrowsO2",
          "catching-o2-v5",
          "catching.cpp",
          { .line = "result = leave(value);" },
          { In, Out, Over },
          { "2 guarded: result = leave(value);",
            "3 leave: sink = value;",
            "2 guarded: }",
            "2 guarded: sink = 7;" } },
        { "overACallThatThrowsO0",
          "catching-o0-v5",
          "catching.cpp",
          { .line = "result = leave(value);" },
          { Over, Over, Over },
          { "2 guarded: result = leave(value);",
            "2 guarded: }",
            "2 guarded: sink = 7;",
            "2 guarded: result = sink;" } },
        { "overACallThatThrowsO2",
          "catching-o2-v5",
          "catching.cpp",
          { .line = "result = leave(value);" },
          { Over, Over, Over },
          { "2 guarded: result = leave(value);",
            "2 guarded: sink = 7;",
            "2 guarded: result = sink;",
            "2 guarded: return result + value;" } },
        { "intoFunctionsOfTwoGuestsUnits",
          "linked-o0-v5",
          "linked.cpp",
          { .function = "run" },
          std::vector(8, In),
          { "1 run: int const here = larger(4, 9);",
            "2 larger<int>: T const result = left < right ? right : left;",
            "2 larger<int>: return result;",
            "1 run: int const here = larger(4, 9);",
            "1 run: int const there = otherSource(5);",
            "2 otherSource: int const most = larger(sameName(value), linkedCalls);",
            "3 sameName: int const local = value * 2;",
            "3 sameName: return local;",
            "2 otherSource: int const most = larger(sameName(value), linkedCalls);" } },
    };
}

} // namespace

TEST_CASE("LiveSteps.showWhatAPersonExpects")
{
    for (auto const& walk: walks())
        DYNAMIC_SECTION(walk.name)
        {
            CHECK(walked(walk.guest, walk.source, walk.start, walk.steps) == walk.seen);
        }
}
