// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/PausedGuestStack.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/LiveGuest.hpp>
#include <isoline/symbols/testing/SourceText.hpp>
#include <isoline/symbols/testing/TestModule.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

// Stacks of running guests at places a person seldom looks at, and values that a person changes.

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace api = isoline::api;
namespace debug = isoline::debug;

namespace
{

using Texts = std::vector<std::string>;

/// Each frame of a stack, the innermost first: `function:line`, or `function` without a line.
[[nodiscard]] Texts textsOf(std::span<LogicalFrame const> frames)
{
    auto texts = Texts {};
    for (auto const& frame: frames)
        texts.push_back(frame.position.has_value()
                            ? std::format("{}: {}", simpleName(frame.function), lineOf(frame))
                            : frame.function);
    return texts;
}

/// A variable of a frame by its name, the innermost of several, its statics last.
[[nodiscard]] std::optional<Value> variableOf(LiveGuest& live,
                                              PausedGuestStack& physical,
                                              LogicalFrame const& frame,
                                              std::string_view name)
{
    auto scopes = live.symbols().scopes(frame);
    std::ranges::stable_sort(scopes, {}, [](Scope const& scope) { return scope.kind == ScopeKind::Statics; });
    for (auto const& scope: scopes)
    {
        auto const page =
            live.symbols().variables(frame, scope, physical.guest(frame.physicalFrame), 0, 1000);
        if (auto const found = std::ranges::find(page.values, name, &Value::name); found != page.values.end())
            return *found;
    }
    return std::nullopt;
}

/// The text of a variable; empty if there is none.
[[nodiscard]] std::string textOf(LiveGuest& live,
                                 PausedGuestStack& physical,
                                 LogicalFrame const& frame,
                                 std::string_view name)
{
    auto const variable = variableOf(live, physical, frame, name);
    return variable.has_value() ? variable->text() : std::string {};
}

/// Loads a module of the test's own into the engine of a guest.
[[nodiscard]] api::Module loadText(LiveGuest const& live, std::string_view wat)
{
    auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return live.load(*bytes);
}

} // namespace

TEST_CASE("LiveStacks.eachFrameOfARecursionHasItsOwnValues")
{
    auto live = LiveGuest { "stack-o0-v5" };
    live.breakAtLineWith("stack.c", "// stop: nested\n");
    auto stops = 0;
    live.onStopped = [&](debug::PausedGuest& paused) {
        auto physical = PausedGuestStack { paused, live.module() };
        auto const frames = live.symbols().stack(physical);
        // The innermost returns first, and leaves the others.
        auto const deepest = stops++;
        auto texts = Texts {};
        for (auto const& frame:
             frames | std::views::filter([](LogicalFrame const& each) { return each.function == "nested"; }))
            texts.push_back(std::format("{} {} {}",
                                        textOf(live, physical, frame, "depth"),
                                        textOf(live, physical, frame, "own"),
                                        textOf(live, physical, frame, "below")));
        auto const below = std::to_array<int>({ 0, 100, 210, 330 });
        auto expected = Texts {};
        for (auto const depth: std::views::iota(deepest, 4))
            expected.push_back(std::format("{} {} {}",
                                           depth,
                                           100 + (10 * depth),
                                           depth == deepest ? below.at(static_cast<std::size_t>(depth)) : 0));
        CHECK(texts == expected);
        return debug::Resume {};
    };
    CHECK(live.run() == 1);
    CHECK(stops == 4);
}

TEST_CASE("LiveStacks.aVariableHasNoValueBeforeItsFunctionIsSetUp")
{
    // In a prologue what the debug information says of a variable is not true yet.
    auto live = LiveGuest { "scalars-o0-v4" };
    auto const behind = live.symbols().placesOfFunction("shadowed").value().places.front().location;
    auto const map = debug::CodeMap::of(live.module()).value();
    auto const first = map.locationOf(behind.function, 0).value();
    REQUIRE(live.symbols().prologueAt(first).has_value());
    REQUIRE(live.debugger().setBreakpoint(live.module(), first).has_value());
    REQUIRE(live.debugger().setBreakpoint(live.module(), behind).has_value());
    auto seen = Texts {};
    live.onStopped = [&](debug::PausedGuest& paused) {
        auto physical = PausedGuestStack { paused, live.module() };
        auto const frame = live.symbols().stack(physical).front();
        seen.push_back(std::format("{} {}", frame.function, textOf(live, physical, frame, "value")));
        return debug::Resume {};
    };
    CHECK(live.run() > 0);
    CHECK(seen == Texts { "shadowed not available", "shadowed 1" });
}

TEST_CASE("LiveStacks.atATrap")
{
    auto live = LiveGuest { "stack-o0-v5", api::bestDispatch(), { .traps = debug::StopOnTrap::Yes } };
    auto stops = 0;
    live.onStopped = [&](debug::PausedGuest& paused) {
        ++stops;
        CHECK(paused.reason() == debug::StopReason::Trap);
        auto physical = PausedGuestStack { paused, live.module() };
        auto const frames = live.symbols().stack(physical);
        CHECK(textsOf(frames) == Texts { "divides: return dividend / divisor;" });
        CHECK(textOf(live, physical, frames.front(), "dividend") == "12");
        CHECK(textOf(live, physical, frames.front(), "divisor") == "0");
        return debug::Resume {};
    };
    auto const result = live.call("divides", { 0 });
    REQUIRE_FALSE(result.has_value());
    CHECK(std::get<api::Trap>(result.error().detail).code == api::TrapCode::IntegerDivideByZero);
    CHECK(stops == 1);
}

TEST_CASE("LiveStacks.inABranchThatNeverReturns")
{
    /// A guest, and what its variable on the stack shows there.
    struct Row
    {
        std::string_view guest;
        std::string_view shown;
        std::string_view explanation; ///< What it says of the reason, if it is not available.
    };
    // Optimised code computes another value in the local that had the frame's address.
    auto const rows = std::vector<Row> {
        { .guest = "frames-o0-v5", .shown = "{\u2026}", .explanation = "" },
        { .guest = "frames-o2-v5", .shown = "not available", .explanation = "stack frame" },
    };
    for (auto const& row: rows)
    {
        CAPTURE(row.guest);
        auto live = LiveGuest { row.guest, api::bestDispatch(), { .traps = debug::StopOnTrap::Yes } };
        auto stops = 0;
        live.onStopped = [&](debug::PausedGuest& paused) {
            ++stops;
            auto physical = PausedGuestStack { paused, live.module() };
            auto const frames = live.symbols().stack(physical);
            REQUIRE(frames.size() == 2);
            CHECK(textsOf(frames).back() == "checked: fail(one * two, one - two);");
            auto const buffer = variableOf(live, physical, frames.back(), "buffer");
            REQUIRE(buffer.has_value());
            CHECK(buffer->text() == row.shown);
            CHECK(buffer->explanation().contains(row.explanation));
            return debug::Resume {};
        };
        CHECK_FALSE(live.call("checked", { 7 }).has_value());
        CHECK(stops == 1);
    }
}

TEST_CASE("LiveStacks.whereTheStackIsUsedUp")
{
    // A recursion without an end, which a person finds by looking at its stack.
    auto live = LiveGuest { "stack-o0-v5", api::bestDispatch(), { .traps = debug::StopOnTrap::Yes } };
    live.breakAtLineWith("stack.c", "if (nested(source) != 460)");
    auto count = std::size_t { 0 };
    live.onStopped = [&](debug::PausedGuest& paused) {
        auto physical = PausedGuestStack { paused, live.module() };
        auto const frames = live.symbols().stack(physical);
        if (paused.reason() == debug::StopReason::Breakpoint)
        {
            auto const source = variableOf(live, physical, frames.front(), "source");
            CHECK((source.has_value() && source->write("100000000").has_value()));
            return debug::Resume {};
        }
        count = frames.size();
        CHECK(count == physical.count());
        CHECK(textsOf(std::span { frames }.last(2))
              == Texts { "nested: below = nested(depth - 1);", "run: if (nested(source) != 460)" });
        // Any of them can be looked at.
        for (auto const index: { std::size_t { 1 }, count / 2, count - 2 })
            CHECK(textOf(live, physical, frames.at(index), "depth")
                  == std::format("{}", 100'000'000 - (count - 2 - index)));
        return debug::Resume {};
    };
    CHECK_FALSE(live.call("run").has_value());
    CHECK(count > 100);
}

TEST_CASE("LiveStacks.atAThrow")
{
    auto live = LiveGuest { "stack-o0-v5", api::bestDispatch(), { .throws = debug::StopOnThrow::Yes } };
    auto stops = 0;
    live.onStopped = [&](debug::PausedGuest& paused) {
        ++stops;
        CHECK(paused.reason() == debug::StopReason::Throw);
        auto physical = PausedGuestStack { paused, live.module() };
        auto const frames = live.symbols().stack(physical);
        CHECK(textsOf(frames) == Texts { "throws: __builtin_wasm_throw(0, thrown);" });
        CHECK(textOf(live, physical, frames.front(), "thrown") == "0x40");
        return debug::Resume {};
    };
    auto const result = live.call("throws", { 0x40 });
    REQUIRE_FALSE(result.has_value());
    CHECK(std::holds_alternative<api::UncaughtException>(result.error().detail));
    CHECK(stops == 1);
}

TEST_CASE("LiveStacks.throughAHostFunctionThatCallsBack")
{
    auto live = LiveGuest { "stack-o0-v5" };
    live.breakAtLineWith("stack.c", "// stop: calls-out");
    live.breakAtLineWith("stack.c", "// stop: called-back");
    auto const calledBack = live.instance().function("calledBack").value();
    auto imports = api::Imports {};
    imports.define("host",
                   "call",
                   api::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
                   api::makeHostFunction([&](api::HostContext& context,
                                             std::span<api::Value const> args,
                                             std::span<api::Value> results) noexcept {
                       return context.invoke(calledBack.address(), args, results);
                   }));
    // A module that passes the host's function on gives a handle to it.
    auto const passing =
        loadText(live, R"((module (func (export "call") (import "host" "call") (param i32) (result i32))))");
    auto const host = api::Ref {
        .kind = api::RefKind::Func,
        .heap = { .kind = isoline::binary::AbstractHeapType::Func },
        .address = live.store().instantiate(passing, imports).value().function("call").value().address()
    };
    auto driver = StepDriver {};
    auto seen = Texts {};
    live.onStopped = [&](debug::PausedGuest& paused) -> debug::Resume {
        auto program = live.program(paused);
        if (auto resume = driver.stopped(program, paused.reason()))
            return *std::move(resume);
        auto physical = PausedGuestStack { paused, live.module() };
        auto const frames = driver.shown();
        if (paused.reason() == debug::StopReason::Step)
        {
            seen = textsOf(frames);
            return {};
        }
        if (frames.front().function == "callsOut")
        {
            // The pointer leads to the host from now on.
            auto const operation = variableOf(live, physical, frames.front(), "operation");
            CHECK((operation.has_value() && operation->text() == "&inTheGuest"));
            auto const instance = paused.frames().front().instance;
            CHECK(paused.setTableElement(instance, 0, 1, host).has_value());
            // It is no function of the guest, and its number is all there is to say.
            CHECK((operation.has_value() && operation->text() == "0x1"));
            return {};
        }
        CHECK(textsOf(frames)
              == Texts { "calledBack: return twice;", "", "callsOut: int result = operation(value);" });
        CHECK(live.symbols().scopes(frames[1]).empty());
        CHECK_FALSE(physical.locationOf(1).has_value());
        CHECK(textOf(live, physical, frames[0], "twice") == "18");
        CHECK(textOf(live, physical, frames[2], "before") == "109");
        // The caller of the host function goes on where it was, with what a person wrote into its frame.
        auto const before = variableOf(live, physical, frames[2], "before");
        CHECK((before.has_value() && before->write("1000").has_value()));
        return driver.step(debug::ResumeKind::StepOut).value_or(debug::Resume {});
    };
    CHECK(live.call("callsOut", { 9 }) == 1018);
    CHECK(seen == Texts { "callsOut: int result = operation(value);" });
}

TEST_CASE("LiveStacks.belowAModuleWithoutDebugInformation")
{
    auto live = LiveGuest { "stack-o0-v5" };
    live.breakAtLineWith("stack.c", "// stop: grown");
    auto const other = loadText(
        live,
        R"((module (func $run (import "guest" "run") (result i32)) (func (export "main") (result i32) (call $run))))");
    CHECK(DwarfSymbols::create(debug::CodeMap::of(other).value()).error().code
          == SymbolErrorCode::NoDebugInformation);
    auto imports = api::Imports {};
    imports.define("guest", "run", live.instance().function("run").value());
    auto const outer = live.store().instantiate(other, imports).value();
    auto driver = StepDriver {};
    auto seen = Texts {};
    auto stops = 0;
    live.onStopped = [&](debug::PausedGuest& paused) -> debug::Resume {
        ++stops;
        auto program = live.program(paused);
        if (auto resume = driver.stopped(program, paused.reason()))
            return *std::move(resume);
        auto physical = PausedGuestStack { paused, live.module() };
        auto const frames = driver.shown();
        if (stops == 1)
        {
            CHECK(textsOf(frames) == Texts { "grows: return *fresh;", "run: if (grows() != 77)", "" });
            CHECK(textOf(live, physical, frames[0], "pages") == "2");
        }
        seen.push_back(textsOf(frames).front());
        // Out of the guest, into what called it.
        return driver.step(debug::ResumeKind::StepOut).value_or(debug::Resume {});
    };
    auto results = std::array<api::Value, 1> {};
    CHECK(outer.call(outer.function("main").value(), {}, results).has_value());
    CHECK(std::get<api::I32>(results[0]).bits == 1);
    CHECK(seen == Texts { "grows: return *fresh;", "run: if (grows() != 77)", "" });
}

TEST_CASE("LiveStacks.aStepInPassesAModuleWithoutDebugInformation")
{
    auto live = LiveGuest { "stack-o0-v5" };
    live.breakAtLineWith("stack.c", "// stop: run");
    auto const other = loadText(live, R"((module (func $run (import "guest" "run") (result i32))
        (func (export "main") (result i32) (drop (call $run)) (call $run))))");
    auto imports = api::Imports {};
    imports.define("guest", "run", live.instance().function("run").value());
    auto const outer = live.store().instantiate(other, imports).value();
    auto driver = StepDriver {};
    auto seen = Texts {};
    live.onStopped = [&](debug::PausedGuest& paused) -> debug::Resume {
        auto program = live.program(paused);
        if (auto resume = driver.stopped(program, paused.reason()))
            return *std::move(resume);
        seen.push_back(textsOf(driver.shown()).front());
        if (seen.size() == 5)
            return {};
        return driver.step(debug::ResumeKind::StepIn).value_or(debug::Resume {});
    };
    auto results = std::array<api::Value, 1> {};
    CHECK(outer.call(outer.function("main").value(), {}, results).has_value());
    CHECK(seen
          == Texts { "run: source = 1;",
                     "run: return 1;",
                     "run: }",
                     "run: if (nested(source) != 460)",
                     "nested: int own = depth * 10 + 100;" });
}

TEST_CASE("LiveStacks.framesAndScopesStayGoodBehindTheStop")
{
    auto live = LiveGuest { "stack-o0-v5" };
    live.breakAtLineWith("stack.c", "// stop: in-the-guest");
    auto kept = std::vector<LogicalFrame> {};
    auto scopes = std::vector<Scope> {};
    live.onStopped = [&](debug::PausedGuest& paused) {
        auto physical = PausedGuestStack { paused, live.module() };
        kept = live.symbols().stack(physical);
        scopes = live.symbols().scopes(kept.front());
        return debug::Resume {};
    };
    CHECK(live.run() == 1);
    CHECK(textsOf(kept)
          == Texts { "inTheGuest: return value + 1;",
                     "callsOut: int result = operation(value);",
                     "run: if (callsOut(5) != 111)" });
    CHECK_FALSE(scopes.empty());
    CHECK(live.symbols().scopes(kept.front()) == scopes);
}

TEST_CASE("LiveStacks.changedValuesAreWhatTheGuestGoesOnWith")
{
    // run() returns as much more as was added to each (scalars.c, `changeable`).
    for (auto const* const guest: { "scalars-o0-v4", "scalars-o0-v4-m64" })
        for (auto const dispatch: api::availableDispatches())
        {
            CAPTURE(guest, static_cast<int>(dispatch));
            auto live = LiveGuest { guest, dispatch };
            live.breakAtLineWith("scalars.c", "// stop: changeable");
            live.onStopped = [&](debug::PausedGuest& paused) {
                auto physical = PausedGuestStack { paused, live.module() };
                auto const frames = live.symbols().stack(physical);
                auto const change = [](std::optional<Value> const& value, std::string_view text) {
                    CHECK((value.has_value() && value->write(text).has_value()));
                    CHECK((value.has_value() && value->text() == text));
                };
                change(variableOf(live, physical, frames.front(), "local"), "103");
                change(variableOf(live, physical, frames.front(), "globalAdded"), "2005");
                auto const node = variableOf(live, physical, frames.front(), "node");
                CHECK(node.has_value());
                if (node.has_value())
                {
                    auto const target = node->children(0, 1).values;
                    CHECK((target.size() == 1 && target.front().name() == "*"));
                    auto const members = target.front().children(0, 10).values;
                    CHECK((members.size() == 2 && members.front().name() == "value"));
                    change(members.front(), "30004");
                }
                // The caller's frame has the structure that the pointer leads to.
                auto const added = variableOf(live, physical, frames.at(1), "added");
                CHECK((added.has_value() && added->children(0, 1).values.at(0).text() == "30004"));
                // What is no value of the type changes nothing.
                auto const local = variableOf(live, physical, frames.front(), "local");
                CHECK(local->write("4294967296").error().code == SymbolErrorCode::OutOfRange);
                CHECK(local->write("many").error().code == SymbolErrorCode::OutOfRange);
                CHECK(local->text() == "103");
                return debug::Resume {};
            };
            CHECK(live.run() == 77 + 100 + 2'000 + 30'000);
        }
}

TEST_CASE("LiveStacks.valuesOfEveryTypeAreWritten")
{
    // The guest itself compares them behind the stop, and returns the line where one is not what it was. (Not
    // `signedChar` and `negative`: clang counts the instructions that load them for the line before.)
    struct Change
    {
        std::string_view guest;
        std::string_view source;
        std::string_view stop;
        std::string_view name;
        std::string_view written;
        std::string_view comparedIn; ///< What stands in the line that finds it changed.
        std::string_view text {};    ///< What it shows then, if that is not what was written.
    };
    auto const changes = std::to_array<Change>({
        { "scalars-o0-v4",
          "scalars.c",
          "integers",
          "unsignedChar",
          "201",
          "signedChar == -5",
          "201 '\\xc9'" },
        { "scalars-o0-v4", "scalars.c", "integers", "letter", "'B'", "letter == 65", "66 'B'" },
        { "scalars-o0-v4", "scalars.c", "integers", "no", "true", "yes && !no" },
        { "scalars-o0-v4", "scalars.c", "integers", "level", "LevelLow", "level == 5" },
        { "scalars-o0-v4", "scalars.c", "integers", "highestWide", "1", "highestWide ==" },
        { "scalars-o0-v4-m64", "scalars.c", "integers", "size", "18446744073709551615", "size == 4000" },
        { "scalars-o0-v4", "scalars.c", "floats", "single", "2.5", "single * 2 == 3" },
        { "scalars-o0-v4", "scalars.c", "floats", "large", "-inf", "large == 1e100" },
        { "scalars-o0-v4", "scalars.c", "pointers", "untyped", "null", "untyped == pointer" },
        { "shapes-o0-v4", "shapes.cpp", "fields", "color", "Blue", "static_cast<int>(unknown) == 9" },
        { "shapes-o0-v5", "shapes.cpp", "fields", "combined", "Read | Write", "combined == 5" },
        { "shapes-o0-v4", "shapes.cpp", "wide-integers", "largest", "5", "negative < 0" },
        // In optimised code `argument` lies in a Wasm local.
        { "inlined-o2-v5", "inlined.cpp", "outer", "argument", "6", "if (outer(source) != 321)" },
    });
    for (auto const& change: changes)
    {
        CAPTURE(change.guest, change.name, change.written);
        auto live = LiveGuest { change.guest };
        live.breakAtLineWith(change.source, std::format("// stop: {}\n", change.stop));
        live.onStopped = [&](debug::PausedGuest& paused) {
            auto physical = PausedGuestStack { paused, live.module() };
            auto const frames = live.symbols().stack(physical);
            auto const variable = variableOf(live, physical, frames.front(), change.name);
            CHECK((variable.has_value() && variable->write(change.written).has_value()));
            CHECK(textOf(live, physical, frames.front(), change.name)
                  == (change.text.empty() ? change.written : change.text));
            return debug::Resume {};
        };
        auto const line = static_cast<int32_t>(lineWith(change.source, change.comparedIn));
        CHECK(live.run() == (change.source == "inlined.cpp" ? -1 : -line));
    }
}
