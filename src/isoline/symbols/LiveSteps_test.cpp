// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/FakeStack.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

// Steps through debug guests that run: what a person sees who steps line by line.

using namespace isoline::symbols;
using testing::lineWith;
namespace api = isoline::api;
namespace debug = isoline::debug;
namespace dwarf = isoline::dwarf;
using debug::ResumeKind;

namespace
{

using Texts = std::vector<std::string>;

/// A client that steps as it is told, the way ISymbolSource::stepPlan() and LogicalFrame::entry say, and
/// writes down what it shows.
class Walker final: public debug::IDebugHandler
{
  public:
    Walker(ISymbolSource& symbols, SourcePosition breakpoint, std::vector<ResumeKind> steps):
        _symbols { &symbols }, _breakpoint { std::move(breakpoint) }, _steps { std::move(steps) }
    {
    }

    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest) override
    {
        // The breakpoint may be met again after the last step.
        if (seen.size() > _steps.size())
            return {};
        auto places = std::vector<std::optional<debug::CodeLocation>> {};
        for (auto const& frame: guest.frames())
            places.push_back(frame.kind == debug::FrameKind::Wasm ? std::optional { frame.location }
                                                                  : std::nullopt);
        auto const where = guest.frames().front().location;
        auto const kind = seen.empty() ? ResumeKind::Continue : _steps[seen.size() - 1];
        if (guest.reason() == debug::StopReason::Step)
            if (auto plan = _symbols->finishStep(where, kind); plan.has_value() && ++turns < MostTurns)
                return *std::move(plan);

        auto stack = testing::FakeStack { std::move(places) };
        auto const frames = _symbols->stack(stack);
        auto hidden = static_cast<std::size_t>(
            std::ranges::find(frames, FrameEntry::Inside, &LogicalFrame::entry) - frames.begin());
        if (guest.reason() == debug::StopReason::Breakpoint)
        {
            auto const asked = std::ranges::find_if(frames, [this](LogicalFrame const& frame) {
                return frame.position.has_value() && frame.position->path == _breakpoint.path
                       && frame.position->line == _breakpoint.line;
            });
            hidden = std::min(hidden, static_cast<std::size_t>(asked - frames.begin()));
        }
        auto const stackFrom = [&frames](std::size_t innermost) {
            return std::span { frames }.subspan(innermost);
        };
        auto isShownNext = kind == ResumeKind::StepIn && hidden > 0 && isSameFrame(stackFrom(hidden), _shown)
                           && lineOf(frames[hidden]) == lineOf(_shown.front());
        if (!isShownNext)
            show(stackFrom(hidden));
        // Going in where a call is about to begin runs nothing, but where the call has no line yet.
        while (
            isShownNext
            || (seen.size() <= _steps.size() && _steps[seen.size() - 1] == ResumeKind::StepIn && hidden > 0))
        {
            --hidden;
            isShownNext = false;
            if (!frames[hidden].position.has_value())
                break;
            show(stackFrom(hidden));
        }
        if (seen.size() > _steps.size())
            return {};
        return _symbols->stepPlan(frames[hidden], where, _steps[seen.size() - 1]);
    }

    Texts seen {};         ///< The stops: how many frames are shown, the innermost one's function and line.
    std::size_t turns = 0; ///< How often a step was not done where it stopped.

    static constexpr auto MostTurns = std::size_t { 1000 };

  private:
    [[nodiscard]] static uint32_t lineOf(LogicalFrame const& frame)
    {
        return frame.position.has_value() ? frame.position->line : 0;
    }

    /// Writes down a stack without its hidden frames.
    void show(std::span<LogicalFrame const> stack)
    {
        _shown.assign(stack.begin(), stack.end());
        seen.push_back(std::format("{} {}", stack.size(), shown(stack.front())));
    }

    [[nodiscard]] std::string shown(LogicalFrame const& frame) const
    {
        // Nothing here is told apart by a namespace without a name.
        constexpr auto Nameless = std::string_view { "(anonymous namespace)::" };
        auto const function = std::string_view { frame.function }.substr(
            frame.function.starts_with(Nameless) ? Nameless.size() : 0);
        if (!frame.position.has_value())
            return std::format("{}: ?", function);
        auto const file = frame.position->path.substr(frame.position->path.rfind('/') + 1);
        if (!frame.position->path.starts_with("/guest/"))
            return std::format("{}: {}", function, file);
        auto const source = dwarf::testing::readGuestFile(file);
        auto line = std::string {};
        for (auto const each: source | std::views::split('\n') | std::views::drop(frame.position->line - 1)
                                  | std::views::take(1))
            line = std::string { std::string_view { each } };
        auto const text =
            std::string_view { line }.substr(std::min(line.find_first_not_of(' '), line.size()));
        auto const code = text.substr(0, text.find("//"));
        return std::format("{}: {}", function, code.substr(0, code.find_last_not_of(' ') + 1));
    }

    ISymbolSource* _symbols;
    SourcePosition _breakpoint; ///< The line that the only breakpoint was set for.
    std::vector<ResumeKind> _steps;
    std::vector<LogicalFrame> _shown; ///< What was shown last.
};

/// Where a walk begins.
struct Start
{
    std::string_view function {}; ///< The name of a function,
    std::string_view line {};     ///< or else what stands in a line.
};

/// Runs a guest up to a breakpoint and steps from there.
/// @param guest The guest.
/// @param source The file its functions are in.
/// @param start Where the breakpoint is.
/// @param steps The steps.
[[nodiscard]] std::unique_ptr<Walker> walked(std::string_view guest,
                                             std::string_view source,
                                             Start const& start,
                                             std::vector<ResumeKind> steps)
{
    auto const engine = api::Engine { api::EngineConfig { .features = isoline::FeatureSet::wasm3(),
                                                          .engine = api::ExecutionEngine::Interpreter,
                                                          .debugCode = api::DebugCode::Emitted } };
    auto const bytes = dwarf::testing::readGuestFile(std::string { guest } + ".wasm");
    auto const module = engine.load(std::as_bytes(std::span { bytes }));
    REQUIRE(module.has_value());
    auto const symbols = DwarfSymbols::create(debug::CodeMap::of(*module).value());
    REQUIRE(symbols.has_value());
    auto const places =
        start.function.empty()
            ? testing::placesOf(**symbols, std::format("/guest/{}", source), lineWith(source, start.line))
            : (*symbols)->placesOfFunction(start.function);
    REQUIRE(places.has_value());

    auto walker = std::make_unique<Walker>(**symbols, places->places.front().position, std::move(steps));
    auto debugger = debug::Debugger { *walker };
    // The first place alone: what stops the guest after it are the steps.
    REQUIRE(debugger.setBreakpoint(*module, places->places.front().location).has_value());
    auto allocator = api::HeapMemoryAllocator {};
    auto store =
        api::Store { engine, allocator, api::StoreOptions { .limits = std::nullopt, .debugger = &debugger } };
    auto const instance = store.instantiate(*module, api::Imports {});
    REQUIRE(instance.has_value());
    if (auto const initialize = instance->typed<void()>("_initialize"))
        REQUIRE(initialize->call(store).has_value());
    auto const run = instance->typed<int32_t()>("run");
    REQUIRE(run.has_value());
    CHECK(run->call(store).has_value());
    CHECK(walker->turns < Walker::MostTurns);
    return walker;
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
            auto const walker = walked(walk.guest, walk.source, walk.start, walk.steps);
            CHECK(walker->seen == walk.seen);
        }
}
