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

/// A client that steps as it is told, and writes down where it stops.
class Walker final: public debug::IDebugHandler
{
  public:
    Walker(ISymbolSource& symbols, Texts sources, std::vector<ResumeKind> steps):
        _symbols { &symbols }, _sources { std::move(sources) }, _steps { std::move(steps) }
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
        // As a client does: what sets the variables up is nothing to show.
        if (auto const prologue = _symbols->prologueAt(where))
            return { .kind = ResumeKind::StepOver, .within = { *prologue } };
        auto stack = testing::FakeStack { std::move(places) };
        auto const frames = _symbols->stack(stack);
        seen.push_back(shown(frames.front()));
        depths.push_back(frames.size());
        if (seen.size() > _steps.size())
            return {};
        return _symbols->stepPlan(frames.front(), where, _steps[seen.size() - 1]);
    }

    Texts seen {}; ///< The stops: the function and the text of the line, without blanks before it.
    std::vector<std::size_t> depths {}; ///< How many frames there are at each.

  private:
    [[nodiscard]] std::string shown(LogicalFrame const& frame) const
    {
        // Nothing here is told apart by a namespace without a name.
        constexpr auto Nameless = std::string_view { "(anonymous namespace)::" };
        auto const function = std::string_view { frame.function }.substr(
            frame.function.starts_with(Nameless) ? Nameless.size() : 0);
        if (!frame.position.has_value())
            return std::format("{}: ?", function);
        auto const file = frame.position->path.substr(frame.position->path.rfind('/') + 1);
        if (!std::ranges::contains(_sources, file))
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
    Texts _sources;
    std::vector<ResumeKind> _steps;
};

/// Runs a guest up to a line and steps from there.
/// @param line The text of the line.
[[nodiscard]] std::unique_ptr<Walker> walked(std::string_view guest,
                                             std::string_view source,
                                             std::string_view line,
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

    auto walker = std::make_unique<Walker>(**symbols, Texts { std::string { source } }, std::move(steps));
    auto debugger = debug::Debugger { *walker };
    auto const places =
        (*symbols)->placesOf(std::format("/guest/{}", source), std::array { lineWith(source, line) }).front();
    REQUIRE(places.has_value());
    // The first place alone: what stops the guest after it are the steps.
    REQUIRE(debugger.setBreakpoint(*module, places->places.front()).has_value());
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
    return walker;
}

constexpr auto In = ResumeKind::StepIn;
constexpr auto Over = ResumeKind::StepOver;
constexpr auto Out = ResumeKind::StepOut;

} // namespace

TEST_CASE("LiveSteps.overStaysInTheInlinedCallUntilItEnds")
{
    auto const walker = walked("inlined-o2-v5", "inlined.cpp", "// stop: innermost", std::vector(7, Over));
    // The optimiser put the lines of `innermost` in another order.
    CHECK(walker->seen
          == Texts { "innermost: sink = tripled;",
                     "innermost: int const tripled = value * 3;",
                     "innermost: sink = tripled;",
                     "innermost: return tripled + 1;",
                     "middle: sink = inner;",
                     "outer: sink = first;",
                     "outer: return first + argument;",
                     "run: if (outer(source) != 321)" });
    CHECK(walker->depths == std::vector<std::size_t> { 4, 4, 4, 4, 3, 2, 2, 1 });
}

TEST_CASE("LiveSteps.outOfAnInlinedCallStopsInItsCaller")
{
    auto const walker = walked("inlined-o2-v5", "inlined.cpp", "// stop: innermost", { Out, Out, Out, Over });
    CHECK(walker->seen
          == Texts { "innermost: sink = tripled;",
                     "middle: sink = inner;",
                     "outer: sink = first;",
                     "run: if (outer(source) != 321)",
                     "run: if (looped(3) != 12)" });
    CHECK(walker->depths == std::vector<std::size_t> { 4, 3, 2, 1, 1 });
}

TEST_CASE("LiveSteps.overGoesRoundALoopLineByLine")
{
    auto const walker = walked("inlined-o2-v5", "inlined.cpp", "// stop: looped", std::vector(9, Over));
    auto const header = std::string { "looped: for (int index = 0; index < count; ++index)" };
    auto const body = std::string { "looped: sum += innermost(index);" };
    auto const last = std::string { "looped: sink = sum;" };
    CHECK(walker->seen
          == Texts { last,
                     header,
                     body,
                     last,
                     header,
                     body,
                     last,
                     header,
                     "looped: return sum;",
                     "run: if (looped(3) != 12)" });
}

TEST_CASE("LiveSteps.intoStopsInAnInlinedCall")
{
    auto const walker = walked("inlined-o2-v5", "inlined.cpp", "// stop: looped", { In, In, In, In, In });
    CHECK(walker->seen
          == Texts { "looped: sink = sum;",
                     "looped: for (int index = 0; index < count; ++index)",
                     "innermost: sink = tripled;",
                     "innermost: return tripled + 1;",
                     "looped: sum += innermost(index);",
                     "looped: sink = sum;" });
}

TEST_CASE("LiveSteps.overALineWithTwoInlinedCallsStaysInTheFrame")
{
    auto const walker = walked("inlined-o2-v5", "inlined.cpp", "int const both", { Over });
    CHECK(walker->seen
          == Texts { "twoCalls: int const both = innermost(value) + innermost(value + 10);",
                     "twoCalls: sink = both;" });
}

TEST_CASE("LiveSteps.intoAndOutOfFunctionsThatWereNotOptimised")
{
    auto const structures =
        walked("shapes-o0-v4", "shapes.cpp", "EXPECT(Point::count == 2 && point", { In, Out, In, Out, Over });
    auto const line = std::string {
        "structures: EXPECT(Point::count == 2 && point.length(3) == 65 && point.length() == 10);"
    };
    // The step from the middle of the line, after the first call, comes to the second.
    CHECK(structures->seen
          == Texts { line,
                     "geometry::Point::length: int const doubled = x * 2;",
                     line,
                     "geometry::Point::length: return x;",
                     line,
                     "structures: EXPECT(geometry::weighted(point, 4) == 40);" });

    auto const calls = walked("shapes-o0-v4", "shapes.cpp", "// stop: calls", { In, Over, Over, Over, Over });
    CHECK(calls->seen
          == Texts { "calls: EXPECT(sumOf(triple, 2) == 642);",
                     "sumOf: int const sum = triple.first + triple.second + triple.third;",
                     "sumOf: return sum * factor;",
                     // After the last line of a function comes the line that called it.
                     "calls: EXPECT(sumOf(triple, 2) == 642);",
                     "calls: EXPECT(built.total() == 18);",
                     "calls: return 0;" });
}
