// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/debug/testing/DebuggedGuest.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/PausedProgram.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/LiveGuest.hpp>
#include <isoline/symbols/testing/SourceText.hpp>
#include <isoline/symbols/testing/TestModule.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

// Programs of several modules: with a source each, without one, and a host between them.

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace api = isoline::api;
namespace debug = isoline::debug;
using debug::ResumeKind;
using debug::testing::DebuggedGuest;

namespace
{

using Texts = std::vector<std::string>;

/// Each frame, the innermost first: `function: line`.
[[nodiscard]] Texts textsOf(std::span<LogicalFrame const> frames)
{
    auto texts = Texts {};
    for (auto const& frame: frames)
        texts.push_back(std::format("{}: {}", simpleName(frame.function), lineOf(frame)));
    return texts;
}

/// Loads a module of the test's own into the engine of a guest.
[[nodiscard]] api::Module loadText(LiveGuest const& live, std::string_view wat)
{
    auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return live.load(*bytes);
}

/// Has the pointer that callsOut() of stack.c calls lead to an export of another instance.
void callInstead(debug::PausedGuest& paused, api::Instance const& instance, std::string_view name)
{
    auto const function = api::Ref { .kind = api::RefKind::Func,
                                     .heap = { .kind = isoline::binary::AbstractHeapType::Func },
                                     .address = instance.function(name).value().address() };
    CHECK(paused.setTableElement(paused.frames().front().instance, 0, 1, function).has_value());
}

} // namespace

TEST_CASE("PausedProgram.isOfTwoModulesWithTheirSources")
{
    auto live = LiveGuest { "stack-o0-v5" };
    live.breakAtLineWith("stack.c", "// stop: calls-out");
    auto const bytes = isoline::dwarf::testing::readGuestFile("loops-o0-v4.wasm");
    auto const loops = live.load(std::as_bytes(std::span { bytes }));
    auto const symbols = DwarfSymbols::create(debug::CodeMap::of(loops).value()).value();
    auto const other = live.store().instantiate(loops, api::Imports {}).value();
    auto const modules = std::to_array<ModuleSymbols>(
        { { .module = loops, .source = *symbols }, { .module = live.module(), .source = live.symbols() } });

    auto driver = StepDriver {};
    auto seen = std::vector<Texts> {};
    live.onStopped = [&](debug::PausedGuest& paused) -> debug::Resume {
        auto program = PausedProgram { paused, modules };
        if (auto plan = driver.stopped(program, paused.reason()))
            return *std::move(plan);
        seen.push_back(textsOf(driver.shown()));
        CHECK(program.sourceOf(1000) == nullptr);
        if (seen.size() == 1)
        {
            callInstead(paused, other, "collatz");
            return driver.step(ResumeKind::StepIn).value();
        }
        if (seen.size() == 3)
            return {};
        // Each frame is read by its own module's source, from its own instance.
        CHECK(program.sourceOf(0) == symbols.get());
        CHECK(program.sourceOf(1) == &live.symbols());
        auto numbers = Texts {};
        for (auto const& frame: driver.shown())
        {
            auto& source = *program.sourceOf(frame.physicalFrame);
            auto const scopes = source.scopes(frame);
            REQUIRE_FALSE(scopes.empty());
            for (auto const& value:
                 source.variables(frame, scopes.front(), program.guest(frame.physicalFrame), 0, 10).values)
                numbers.push_back(std::format("{} {}", value.name(), value.text()));
        }
        CHECK(numbers == Texts { "number 6", "value 6" });
        return driver.step(ResumeKind::StepOut).value();
    };
    CHECK(live.call("callsOut", { 6 }) == 106 + 8);
    auto const caller = std::string { "callsOut: int result = operation(value);" };
    CHECK(seen == std::vector<Texts> { { caller }, { "collatz: int turns = 0;", caller }, { caller } });
}

TEST_CASE("PausedProgram.stepsPastAModuleWithoutASource")
{
    // What the line calls has nothing to show, so that a step in ends at the next one, as one over does.
    for (auto const kind: { ResumeKind::StepIn, ResumeKind::StepOver })
    {
        CAPTURE(static_cast<int>(kind));
        auto live = LiveGuest { "stack-o0-v5" };
        live.breakAtLineWith("stack.c", "// stop: calls-out");
        auto const foreign = loadText(live, R"((module
            (func $twice (param i32) (result i32) (i32.add (local.get 0) (local.get 0)))
            (func (export "call") (param i32) (result i32) (call $twice (local.get 0)))))");
        auto const other = live.store().instantiate(foreign, api::Imports {}).value();
        auto driver = StepDriver {};
        auto seen = Texts {};
        live.onStopped = [&](debug::PausedGuest& paused) -> debug::Resume {
            auto program = live.program(paused);
            if (program.innermost().source == nullptr)
            {
                auto const map = debug::CodeMap::of(foreign).value();
                CHECK(program.innermostBody() == map.bodyOf(paused.frames().front().location.function));
            }
            if (auto plan = driver.stopped(program, paused.reason()))
                return *std::move(plan);
            seen.push_back(textsOf(driver.shown()).front());
            if (seen.size() == 2)
                return {};
            callInstead(paused, other, "call");
            return driver.step(kind).value();
        };
        CHECK(live.call("callsOut", { 5 }) == 115);
        CHECK(seen
              == Texts { "callsOut: int result = operation(value);", "callsOut: return before + result;" });
    }
}

TEST_CASE("PausedProgram.aPauseAskedForWhileTheHostRunsEndsAStep")
{
    // The step goes into a module without a source, whose host function calls the guest again.
    auto live = LiveGuest { "stack-o0-v5" };
    live.breakAtLineWith("stack.c", "// stop: calls-out");
    auto const calledBack = live.instance().function("calledBack").value();
    auto const isAsked = GENERATE(true, false);
    CAPTURE(isAsked);
    auto imports = api::Imports {};
    imports.define("host",
                   "call",
                   api::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
                   api::makeHostFunction([&](api::HostContext& context,
                                             std::span<api::Value const> args,
                                             std::span<api::Value> results) noexcept {
                       if (isAsked)
                           live.debugger().requestPause();
                       return context.invoke(calledBack.address(), args, results);
                   }));
    auto const foreign = loadText(live, R"((module
        (import "host" "call" (func $host (param i32) (result i32)))
        (func (export "call") (param i32) (result i32) (call $host (local.get 0)))))");
    auto const other = live.store().instantiate(foreign, imports).value();
    auto driver = StepDriver {};
    auto seen = Texts {};
    auto answered = std::vector<bool> {};
    live.onStopped = [&](debug::PausedGuest& paused) -> debug::Resume {
        auto program = live.program(paused);
        if (auto plan = driver.stopped(program, paused.reason()))
            return *std::move(plan);
        seen.push_back(textsOf(driver.shown()).front());
        answered.push_back(paused.answersPauseRequest());
        if (seen.size() == 2)
            return {};
        callInstead(paused, other, "call");
        return driver.step(ResumeKind::StepIn).value();
    };
    CHECK(live.call("callsOut", { 5 }) == 115);
    // It is shown where the guest goes on, before what sets the function up, where the step would go on.
    CHECK(seen
          == Texts { "callsOut: int result = operation(value);",
                     isAsked ? "calledBack: {" : "calledBack: int twice = value * 2;" });
    CHECK(answered == std::vector { false, isAsked });
}

TEST_CASE("PausedProgram.mayHaveNoFrames")
{
    // The host function that traps has taken the place of the only one of the guest.
    auto live = LiveGuest { "stack-o0-v5", api::bestDispatch(), { .traps = debug::StopOnTrap::Yes } };
    auto const module = loadText(
        live, R"((module (import "host" "trap" (func $trap)) (func (export "main") (return_call $trap))))");
    auto imports = api::Imports {};
    imports.define(
        "host",
        "trap",
        api::FuncType {},
        api::makeHostFunction(
            [](api::HostContext& /*context*/,
               std::span<api::Value const> /*args*/,
               std::span<api::Value> /*results*/) noexcept -> std::expected<void, isoline::runtime::Abrupt> {
                return std::unexpected { isoline::runtime::Abrupt {
                    isoline::runtime::Trap { isoline::runtime::TrapCode::HostTrap } } };
            }));
    auto const instance = live.store().instantiate(module, imports).value();
    auto driver = StepDriver {};
    auto stops = 0;
    live.onStopped = [&](debug::PausedGuest& paused) {
        ++stops;
        CHECK(paused.reason() == debug::StopReason::Trap);
        CHECK(paused.frames().empty());
        auto program = live.program(paused);
        CHECK_FALSE(program.innermost().where.has_value());
        CHECK(program.innermostBody() == debug::OffsetRange {});
        CHECK(program.sourceOf(0) == nullptr);
        CHECK_FALSE(driver.stopped(program, paused.reason()).has_value());
        CHECK(driver.shown().empty());
        return driver.step(ResumeKind::StepOver).value();
    };
    CHECK_FALSE(instance.call(instance.function("main").value(), {}, {}).has_value());
    CHECK(stops == 1);
}

TEST_CASE("PausedProgram.stepsPastAFunctionWithoutLinesOfAModuleWithThem")
{
    // $bare has no lines, and is called through a table, so that nothing but the step itself comes to it.
    auto debugged = DebuggedGuest { api::bestDispatch() };
    auto const module = debugged.load("a", R"((module (type $f (func (param i32) (result i32)))
        (table funcref (elem $bare))
        (func $bare (type $f) (local.get 0))
        (func $seen (type $f) (local.get 0))
        (func (export "main") (type $f) (local i32)
            (local.set 1 (call_indirect (type $f) (local.get 0) (i32.const 0)))
            (local.set 1 (i32.const 3))
            (loop
                (drop (call_indirect (type $f) (local.get 1) (i32.const 0)))
                (br_if 0 (local.tee 1 (i32.sub (local.get 1) (i32.const 1)))))
            (local.set 1 (i32.add (call_indirect (type $f) (local.get 0) (i32.const 0))
                                  (call $seen (local.get 0))))
            (local.get 1))))");
    auto const map = debug::CodeMap::of(module.module).value();
    auto const address = [&](uint32_t function, uint32_t instruction) {
        return uint64_t { module.at(function, instruction).offset } - map.codeSectionOffset();
    };
    auto const endOf = [&](uint32_t function) {
        return uint64_t { map.bodyOf(function).value().end } - map.codeSectionOffset();
    };
    constexpr auto Begins = isoline::dwarf::LineFlags::IsStatement | isoline::dwarf::LineFlags::PrologueEnd;
    constexpr auto Statement = isoline::dwarf::LineFlags::IsStatement;
    auto lines = LineProgram {};
    lines.row(address(1, 0), 1, 20, Begins).end(endOf(1));
    lines
        .row(address(2, 0), 1, 10, Begins)     // the call through the table
        .row(address(2, 4), 1, 11, Statement)  // the loop
        .row(address(2, 17), 1, 12, Statement) // both calls
        .row(address(2, 24), 1, 13, Statement)
        .end(endOf(2));
    auto builder = isoline::dwarf::testing::SectionBuilder {};
    builder.abbreviation(1,
                         isoline::dwarf::Tag::CompileUnit,
                         isoline::dwarf::HasChildren::No,
                         { { .name = isoline::dwarf::At::StmtList, .form = isoline::dwarf::Form::SecOffset },
                           { .name = isoline::dwarf::At::CompDir, .form = isoline::dwarf::Form::String } });
    constexpr auto Files = std::array { std::string_view { "a.c" } };
    auto const table = lineTable(builder, Files, lines);
    builder.unit({ .version = 4 });
    builder.entry(1, isoline::dwarf::testing::Bytes {}.u32(table).string("/work"));
    auto const symbols = DwarfSymbols::createFrom(map, builder.sections(), {}).value();
    auto const modules = std::to_array<ModuleSymbols>({ { .module = module.module, .source = *symbols } });
    static_cast<void>(debugged.breakAt(module, 2, 0));

    // The lines that steps of one kind stop at.
    auto const linesOf = [&](ResumeKind kind) {
        auto driver = StepDriver {};
        auto seen = std::vector<uint32_t> {};
        debugged.intercept = [&](debug::PausedGuest& paused) -> std::optional<debug::Resume> {
            auto program = PausedProgram { paused, modules };
            if (auto plan = driver.stopped(program, paused.reason()))
                return plan;
            auto const shown = driver.shown();
            auto const& position = shown.front().position;
            seen.push_back(position.has_value() ? position->line : 0);
            return seen.back() == 13 || seen.size() == 20 ? std::optional { debug::Resume {} }
                                                          : driver.step(kind);
        };
        CHECK(debugged.call(debugged.instantiate(module), "main", 7) == 14U);
        return seen;
    };
    // The line of the first call and the loop, all of its turns, are passed at once; $seen is not.
    CHECK(linesOf(ResumeKind::StepIn) == std::vector { 10U, 11U, 12U, 20U, 12U, 13U });
    CHECK(linesOf(ResumeKind::StepOver) == std::vector { 10U, 11U, 12U, 13U });
}
