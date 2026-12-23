// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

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
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Extern.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/debug/testing/DebuggedGuest.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Store.hpp>

// Stops of real guests as they trap and as they throw, under every dispatch. A guest's functions are numbered
// as a stop's text names them: by code index, without the imported ones.

using isoline::api::CallError;
using isoline::api::StoreLimits;
using isoline::api::Trap;
using isoline::api::TrapCode;
using isoline::debug::DebuggerOptions;
using isoline::debug::PausedGuest;
using isoline::debug::Resume;
using isoline::debug::ResumeKind;
using isoline::debug::StopAtEntry;
using isoline::debug::StopOnThrow;
using isoline::debug::StopOnTrap;
using isoline::debug::StopReason;
using isoline::debug::ThrowInstruction;
using isoline::debug::ThrownException;
using isoline::debug::testing::DebuggedGuest;
using isoline::debug::testing::isInterrupted;
using isoline::interpreter::Dispatch;
namespace runtime = isoline::runtime;

namespace
{

using Stops = std::vector<std::string>;

constexpr auto OnTraps = DebuggerOptions { .traps = StopOnTrap::Yes };
constexpr auto OnThrows = DebuggerOptions { .throws = StopOnThrow::Yes };

/// The dispatches this build compiled, one per run of the calling test case.
[[nodiscard]] Dispatch eachDispatch()
{
    return GENERATE(from_range(isoline::api::availableDispatches()));
}

/// The trap @p outcome is; nothing where it is none.
[[nodiscard]] std::optional<TrapCode> trapOf(std::expected<uint32_t, CallError> const& outcome)
{
    if (outcome.has_value())
        return std::nullopt;
    auto const* const trap = std::get_if<Trap>(&outcome.error().detail);
    return trap == nullptr ? std::nullopt : std::optional { trap->code };
}

/// Limits of @p steps steps.
[[nodiscard]] StoreLimits stepLimits(uint64_t steps)
{
    auto limits = StoreLimits {};
    limits.maxSteps = steps;
    return limits;
}

/// Defines the import "host" @p name of @p guest, of type (i32) -> (i32), as @p function, which is given what
/// calls a function of the calling instance, by index, with the host function's own argument.
template <typename Function>
void defineHostAs(DebuggedGuest& guest, std::string name, Function function)
{
    guest.imports.define(
        "host",
        std::move(name),
        isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
        runtime::makeHostFunction(
            [function](runtime::HostContext& context,
                       std::span<runtime::Value const> args,
                       std::span<runtime::Value> results) noexcept -> std::expected<void, runtime::Abrupt> {
                auto const& caller = context.store().moduleInstance(context.callerInstance().value());
                return function([&](uint32_t index) {
                    return context.invoke(caller.functions.at(index), args, results);
                });
            }));
}

/// Function 1, the export "main", calls function 0, which traps for the argument 0: at its instruction 2.
constexpr auto DividingGuest = std::string_view { R"((module (type $unary (func (param i32) (result i32)))
    (func $divide (type $unary) (i32.div_u (i32.const 6) (local.get 0)))
    (func (export "main") (type $unary) (call $divide (local.get 0)))))" };

/// The host function "call" (function 0) is called by "calls" and "divides", which then divides by its
/// argument, and tail-called by $tail, which "below" calls, and then divides likewise. Function 1, $divide,
/// divides by its argument.
constexpr auto HostCallingGuest = std::string_view { R"((module (type $unary (func (param i32) (result i32)))
    (import "host" "call" (func $host (type $unary)))
    (func $divide (type $unary) (i32.div_u (i32.const 6) (local.get 0)))
    (func (export "calls") (type $unary) (call $host (local.get 0)))
    (func (export "divides") (type $unary)
        (drop (call $host (local.get 0)))
        (i32.div_u (i32.const 6) (local.get 0)))
    (func $tail (export "tailCalls") (type $unary) (return_call $host (local.get 0)))
    (func (export "below") (type $unary)
        (drop (call $tail (local.get 0)))
        (i32.div_u (i32.const 6) (local.get 0)))))" };

} // namespace

TEST_CASE("DebugTraps.namesTheTrappingInstruction")
{
    struct Row
    {
        std::string_view name;
        std::string_view body; ///< Function 0's, of type (i32) -> (i32); function 1 calls it with 0.
        TrapCode code;
        std::string_view stop;
        StoreLimits limits {};
    };
    auto shallow = StoreLimits {};
    shallow.maxCallDepth = 3;
    auto const dispatch = eachDispatch();
    for (auto const& row: std::to_array<Row>({
             { "an unreachable", "unreachable", TrapCode::Unreachable, "Trap a0:0 a1:1" },
             { "a division",
               "(i32.div_u (i32.const 6) (local.get 0))",
               TrapCode::IntegerDivideByZero,
               "Trap a0:2 a1:1" },
             { "a load", "(i32.load (i32.const -4))", TrapCode::OutOfBoundsMemoryAccess, "Trap a0:1 a1:1" },
             { "an indirect call of another type",
               "(call_indirect (type $unary) (local.get 0) (i32.const 0))",
               TrapCode::IndirectCallTypeMismatch,
               "Trap a0:2 a1:1" },
             { "a tail call of another type, whose frame still stands",
               "(return_call_indirect (type $unary) (local.get 0) (i32.const 0))",
               TrapCode::IndirectCallTypeMismatch,
               "Trap a0:2 a1:1" },
             { "a call too deep",
               "(call $trapping (local.get 0))",
               TrapCode::CallStackExhausted,
               "Trap a0:1 a0:1 a1:1",
               shallow },
             { "a loop out of steps",
               "(loop $again (br $again)) unreachable",
               TrapCode::StepLimitExceeded,
               "Trap a0:1 a1:1",
               stepLimits(100) },
         }))
    {
        CAPTURE(row.name);
        auto debugged = DebuggedGuest { dispatch, OnTraps, row.limits };
        auto const module = debugged.load("a",
                                          std::format(R"((module
            (type $unary (func (param i32) (result i32))) (type $nullary (func))
            (memory 1) (table funcref (elem $other))
            (func $trapping (type $unary) {})
            (func (export "main") (type $unary) (call $trapping (local.get 0)))
            (func $other (type $nullary))))",
                                                      row.body));
        auto const instance = debugged.instantiate(module);
        debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
            CHECK(guest.trap().value().code == row.code);
            CHECK_FALSE(guest.breakpoint().has_value());
            CHECK_FALSE(guest.thrown().has_value());
            return std::nullopt;
        };
        CHECK(trapOf(debugged.call(instance, "main", 0)) == row.code);
        CHECK(debugged.stops == Stops { std::string { row.stop } });
    }
}

TEST_CASE("DebugTraps.aStartFunctionsTrapStops")
{
    auto debugged = DebuggedGuest { eachDispatch(), OnTraps };
    auto const module = debugged.load("a", "(module (func $start nop unreachable) (start $start))");
    CHECK_FALSE(debugged.store().instantiate(module.module, debugged.imports).has_value());
    CHECK(debugged.stops == Stops { "Trap a0:1" });
}

TEST_CASE("DebugTraps.theTrapEndsTheCallWhateverIsReturned")
{
    using enum ResumeKind;
    auto const kind = GENERATE(Continue, Proceed, StepIn, StepOver, StepOut, Terminate);
    CAPTURE(static_cast<int>(kind));
    auto const code = kind == Terminate ? TrapCode::Interrupted : TrapCode::IntegerDivideByZero;
    auto debugged = DebuggedGuest { eachDispatch(), OnTraps };
    debugged.resumes.push_back(Resume { .kind = kind });
    SECTION("the call from the embedder")
    {
        auto const module = debugged.load("a", DividingGuest);
        auto const instance = debugged.instantiate(module);
        CHECK(trapOf(debugged.call(instance, "main", 0)) == code);
        CHECK(debugged.stops == Stops { "Trap a0:2 a1:1" });
        // A step and a termination end with it: nothing is left for the next call.
        CHECK(debugged.call(instance, "main", 1) == 6U);
        CHECK(debugged.stops.size() == 1);
    }
    SECTION("the call from a host function, which passes it on")
    {
        debugged.defineHost({ 1 });
        auto const module = debugged.load("a", HostCallingGuest);
        auto const instance = debugged.instantiate(module);
        CHECK(trapOf(debugged.call(instance, "calls", 0)) == code);
        CHECK(debugged.stops == Stops { "Trap a0:2 host a1:1" });
        CHECK(debugged.call(instance, "calls", 1) == 6U);
        CHECK(debugged.stops.size() == 1);
    }
}

TEST_CASE("DebugTraps.theAnswerSaysHowTheGuestGoesOnAfterASwallowedTrap")
{
    using enum ResumeKind;
    auto const kind = GENERATE(Continue, Proceed, StepIn, StepOver, StepOut, Terminate);
    CAPTURE(static_cast<int>(kind));
    auto const isStep = kind == StepIn || kind == StepOver || kind == StepOut;
    auto debugged = DebuggedGuest { eachDispatch(), OnTraps };
    auto const module = debugged.load("a", HostCallingGuest);
    // The offsets of the frame that goes on, which a step does not go on within: it is not the one it began
    // in.
    auto const answer = Resume { .kind = kind, .within = { module.range(1, 0, 3) } };
    auto const check = [&](Stops expected, std::string_view lastStep) {
        auto const instance = debugged.instantiate(module);
        auto const outcome = debugged.call(instance, "calls", 0);
        if (kind == Terminate)
            CHECK(isInterrupted(outcome));
        else
            CHECK(outcome == 0U);
        if (!lastStep.empty())
            expected.emplace_back(lastStep);
        CHECK(debugged.stops == expected);
    };
    SECTION("in the guest below")
    {
        debugged.defineHost({ 1 }, DebuggedGuest::Failures::Swallowed);
        debugged.resumes = { answer };
        check({ "Trap a0:2 host a1:1" }, isStep ? "Step a1:2" : "");
    }
    SECTION("with a step in progress")
    {
        debugged.defineHost({ 1 }, DebuggedGuest::Failures::Swallowed);
        std::ignore = debugged.breakAt(module, 1, 1);
        debugged.resumes = { Resume { StepOver }, answer };
        check({ "Breakpoint a1:1", "Trap a0:2 host a1:1" }, isStep || kind == Proceed ? "Step a1:2" : "");
    }
    // The host function calls what traps, and has nothing to do where it is called within that.
    auto calls = uint32_t { 0 };
    SECTION("where the call that trapped has no frame left")
    {
        // It calls $tail, whose tail call of it traps.
        defineHostAs(debugged, "call", [&calls](auto const& call) -> std::expected<void, runtime::Abrupt> {
            if (calls++ > 0)
                return std::unexpected { runtime::Abrupt { Trap { TrapCode::HostTrap } } };
            CHECK_FALSE(call(4).has_value());
            return {};
        });
        debugged.resumes = { answer };
        check({ "Trap host a1:1" }, isStep ? "Step a1:2" : "");
    }
    SECTION("where the first host function passes it on and the next swallows it")
    {
        // The host function calls "calls", which has it call $divide.
        defineHostAs(debugged, "call", [&calls](auto const& call) -> std::expected<void, runtime::Abrupt> {
            if (calls++ > 0)
                return call(1);
            CHECK_FALSE(call(2).has_value());
            return {};
        });
        debugged.resumes = { answer };
        check({ "Trap a0:2 host a1:1 host a1:1" }, isStep ? "Step a1:2" : "");
    }
    SECTION("where the host function calls the guest again")
    {
        auto again = std::optional<bool> {};
        defineHostAs(debugged, "call", [&](auto const& call) -> std::expected<void, runtime::Abrupt> {
            if (calls++ > 0)
                return {};
            CHECK_FALSE(call(1).has_value());
            again = call(2).has_value();
            return {};
        });
        debugged.resumes = { answer };
        auto const laterStep = isStep ? std::string_view { "Step a1:2" } : std::string_view {};
        check({ "Trap a0:2 host a1:1" }, kind == StepIn ? "Step a1:0 host a1:1" : laterStep);
        // A termination ends what it calls next, too.
        CHECK(again == (kind != Terminate));
    }
}

TEST_CASE("DebugTraps.aTrapAnswersThePauseRequestsBeforeIt")
{
    auto debugged = DebuggedGuest { eachDispatch(), OnTraps };
    auto const module = debugged.load("a", DividingGuest);
    auto const instance = debugged.instantiate(module);
    auto const breakpoint = debugged.breakAt(module, 0, 2);
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        if (guest.reason() == StopReason::Breakpoint)
        {
            CHECK(debugged.debugger().clearBreakpoint(breakpoint).has_value());
            debugged.debugger().requestPause();
        }
        return std::nullopt;
    };
    SECTION("so the next call does not pause")
    {
        CHECK(trapOf(debugged.call(instance, "main", 0)) == TrapCode::IntegerDivideByZero);
        CHECK(debugged.call(instance, "main", 1) == 6U);
        CHECK(debugged.stops == Stops { "Breakpoint a0:2 a1:1", "Trap a0:2 a1:1" });
    }
    SECTION("unless it is answered by Proceed")
    {
        debugged.resumes = { Resume {}, Resume { ResumeKind::Proceed } };
        CHECK(trapOf(debugged.call(instance, "main", 0)) == TrapCode::IntegerDivideByZero);
        CHECK(debugged.call(instance, "main", 1) == 6U);
        CHECK(debugged.stops == Stops { "Breakpoint a0:2 a1:1", "Trap a0:2 a1:1", "Pause a1:0" });
    }
}

TEST_CASE("DebugTraps.reportsANestedTrapOnce")
{
    auto debugged = DebuggedGuest { eachDispatch(), OnTraps };
    SECTION("through one host function")
    {
        debugged.defineHost({ 1 });
        auto const module = debugged.load("a", HostCallingGuest);
        auto const instance = debugged.instantiate(module);
        CHECK(trapOf(debugged.call(instance, "calls", 0)) == TrapCode::IntegerDivideByZero);
        CHECK(trapOf(debugged.call(instance, "below", 0)) == TrapCode::IntegerDivideByZero);
        CHECK(debugged.stops == Stops { "Trap a0:2 host a1:1", "Trap a0:2 host a4:1" });
    }
    SECTION("through several")
    {
        // It has the host call it again until its argument is 0.
        defineHostAs(debugged, "call", [](auto const& call) { return call(1); });
        auto const module = debugged.load("a", R"((module (type $unary (func (param i32) (result i32)))
            (import "host" "call" (func $host (type $unary)))
            (func (export "down") (type $unary)
                (if (i32.eqz (local.get 0)) (then unreachable))
                (call $host (i32.sub (local.get 0) (i32.const 1))))))");
        auto const instance = debugged.instantiate(module);
        CHECK(trapOf(debugged.call(instance, "down", 3)) == TrapCode::Unreachable);
        CHECK(debugged.stops == Stops { "Trap a0:3 host a0:8 host a0:8 host a0:8" });
    }
    SECTION("where the host function called the guest again before it passes it on")
    {
        // As one that cleans up. Function 2 is "calls" of a host function that then does nothing.
        auto depth = uint32_t { 0 };
        defineHostAs(debugged, "call", [&depth](auto const& call) -> std::expected<void, runtime::Abrupt> {
            if (depth++ > 0)
                return {};
            auto outcome = call(1);
            CHECK(call(2).has_value());
            return outcome;
        });
        auto const module = debugged.load("a", HostCallingGuest);
        auto const instance = debugged.instantiate(module);
        CHECK(trapOf(debugged.call(instance, "calls", 0)) == TrapCode::IntegerDivideByZero);
        CHECK(depth == 2);
        CHECK(debugged.stops == Stops { "Trap a0:2 host a1:1" });
    }
}

TEST_CASE("DebugTraps.aTrapSwallowedWithinACleanUpKeepsTheFirstReportedOnce")
{
    // "main" calls "outer", which passes function 4's trap on once it called function 2 to clean up, whose
    // call of "inner" swallows another of function 4's.
    auto debugged = DebuggedGuest { eachDispatch(), OnTraps };
    defineHostAs(debugged, "inner", [](auto const& call) -> std::expected<void, runtime::Abrupt> {
        CHECK_FALSE(call(4).has_value());
        return {};
    });
    defineHostAs(debugged, "outer", [](auto const& call) -> std::expected<void, runtime::Abrupt> {
        auto outcome = call(4);
        CHECK(call(2).has_value());
        return outcome;
    });
    auto const cleanUp = GENERATE("(call $inner (local.get 0))", "(return_call $inner (local.get 0))");
    auto const module = debugged.load("a",
                                      std::format(R"((module (type $unary (func (param i32) (result i32)))
        (import "host" "inner" (func $inner (type $unary)))
        (import "host" "outer" (func $outer (type $unary)))
        (func (type $unary) {})
        (func (export "main") (type $unary) (call $outer (local.get 0)))
        (func (type $unary) unreachable)))",
                                                  cleanUp));
    auto const instance = debugged.instantiate(module);
    CHECK(trapOf(debugged.call(instance, "main", 0)) == TrapCode::Unreachable);
    REQUIRE(debugged.stops.size() == 2);
    CHECK(debugged.stops[0] == "Trap a2:0 host a1:1");
    CHECK(debugged.stops[1].starts_with("Trap a2:0 host "));
}

TEST_CASE("DebugTraps.reportsALaterTrapAfterASwallowedOne")
{
    auto debugged = DebuggedGuest { eachDispatch(), OnTraps };
    SECTION("of the guest that went on")
    {
        debugged.defineHost({ 1 }, DebuggedGuest::Failures::Swallowed);
        auto const module = debugged.load("a", HostCallingGuest);
        auto const instance = debugged.instantiate(module);
        CHECK(trapOf(debugged.call(instance, "divides", 0)) == TrapCode::IntegerDivideByZero);
        CHECK(debugged.stops == Stops { "Trap a0:2 host a2:1", "Trap a2:5" });
    }
    SECTION("of the host function's next call")
    {
        debugged.defineHost({ 1, 1 }, DebuggedGuest::Failures::Swallowed);
        auto const module = debugged.load("a", HostCallingGuest);
        auto const instance = debugged.instantiate(module);
        CHECK(debugged.call(instance, "calls", 0) == 0U);
        CHECK(debugged.stops == Stops { "Trap a0:2 host a1:1", "Trap a0:2 host a1:1" });
        // And of the embedder's next.
        CHECK(debugged.call(instance, "calls", 1) == 6U);
        CHECK(debugged.call(instance, "calls", 0) == 0U);
        CHECK(debugged.stops.size() == 4);
    }
    SECTION("of a host function, where the guest between ended without another instruction")
    {
        // "outer" is called by function 3, and calls function 2, whose tail call of "inner" ends it.
        defineHostAs(debugged, "inner", [](auto const& call) -> std::expected<void, runtime::Abrupt> {
            CHECK_FALSE(call(4).has_value());
            return {};
        });
        defineHostAs(debugged, "outer", [](auto const& call) -> std::expected<void, runtime::Abrupt> {
            CHECK(call(2).has_value());
            return std::unexpected { runtime::Abrupt { Trap { TrapCode::HostTrap } } };
        });
        auto const module = debugged.load("a", R"((module (type $unary (func (param i32) (result i32)))
            (import "host" "inner" (func $inner (type $unary)))
            (import "host" "outer" (func $outer (type $unary)))
            (func (type $unary) (return_call $inner (local.get 0)))
            (func (export "main") (type $unary) (call $outer (local.get 0)))
            (func (type $unary) unreachable)))");
        auto const instance = debugged.instantiate(module);
        CHECK(trapOf(debugged.call(instance, "main", 0)) == TrapCode::HostTrap);
        CHECK(debugged.stops == Stops { "Trap a2:0 host host a1:1", "Trap a1:1" });
    }
}

TEST_CASE("DebugTraps.aTrapOfAHostFunctionIsItsCallers")
{
    auto debugged = DebuggedGuest { eachDispatch(), OnTraps };
    defineHostAs(debugged, "call", [](auto const& /*call*/) -> std::expected<void, runtime::Abrupt> {
        return std::unexpected { runtime::Abrupt { Trap { TrapCode::HostTrap } } };
    });
    auto const module = debugged.load("a", HostCallingGuest);
    auto const instance = debugged.instantiate(module);
    CHECK(trapOf(debugged.call(instance, "calls", 1)) == TrapCode::HostTrap);
    // Tail-called, it took its caller's frame.
    CHECK(trapOf(debugged.call(instance, "below", 1)) == TrapCode::HostTrap);
    CHECK(trapOf(debugged.call(instance, "tailCalls", 1)) == TrapCode::HostTrap);
    CHECK(debugged.stops == Stops { "Trap a1:1", "Trap a4:1", "Trap" });
}

TEST_CASE("DebugTraps.aHostFunctionsFailureIsNoTrap")
{
    auto debugged = DebuggedGuest { eachDispatch(), OnTraps };
    defineHostAs(debugged, "call", [](auto const& /*call*/) -> std::expected<void, runtime::Abrupt> {
        return std::unexpected { runtime::Abrupt {
            runtime::HostFailure { .code = 3, .mismatch = std::nullopt } } };
    });
    auto const module = debugged.load("a", HostCallingGuest);
    auto const instance = debugged.instantiate(module);
    CHECK_FALSE(debugged.call(instance, "calls", 1).has_value());
    CHECK(debugged.stops.empty());
}

TEST_CASE("DebugTraps.aTrapAfterATailCalledHostFunctionNamesItsInstruction")
{
    // The frame stood at its call of $tail while the host function ran, and goes on from there.
    auto debugged = DebuggedGuest { eachDispatch(), OnTraps };
    debugged.defineHost({});
    auto const module = debugged.load("a", HostCallingGuest);
    auto const instance = debugged.instantiate(module);
    CHECK(trapOf(debugged.call(instance, "below", 0)) == TrapCode::IntegerDivideByZero);
    CHECK(debugged.stops == Stops { "Trap a4:5" });
}

TEST_CASE("DebugTraps.aTailCallThatOverflowsReportsTheRemainingFrames")
{
    auto const guest = std::format(R"((module (type $unary (func (param i32) (result i32)))
        (func $big (type $unary) (local {}) (local.get 0))
        (func $tail (export "tail") (type $unary) (return_call $big (local.get 0)))
        (func (export "main") (type $unary) nop (call $tail (local.get 0)))))",
                                   [] {
                                       auto locals = std::string {};
                                       for ([[maybe_unused]] auto const local: std::views::iota(0, 2'000))
                                           locals += "i64 ";
                                       return locals;
                                   }());
    auto small = StoreLimits {};
    small.maxStackValues = 1'000;
    // The callee's entry is the third step: main's, $tail's and its own.
    auto const [limits, code] = GENERATE_COPY(std::pair { small, TrapCode::CallStackExhausted },
                                              std::pair { stepLimits(2), TrapCode::StepLimitExceeded });
    auto debugged = DebuggedGuest { eachDispatch(), OnTraps, limits };
    auto const module = debugged.load("a", guest);
    auto const instance = debugged.instantiate(module);
    CHECK(trapOf(debugged.call(instance, "main", 0)) == code);
    CHECK(debugged.stops == Stops { "Trap a2:2" });
    if (code != TrapCode::CallStackExhausted)
        return;
    // The embedder's own call has no frame left.
    CHECK(trapOf(debugged.call(instance, "tail", 0)) == code);
    CHECK(debugged.stops == Stops { "Trap a2:2", "Trap" });
}

TEST_CASE("DebugTraps.aStepLimitDuringUnwindingReportsTheRemainingFrames")
{
    // The handler is a loop's label, whose poll traps: the third step, after two entries. The frame that
    // threw is gone.
    auto debugged = DebuggedGuest { eachDispatch(), OnTraps, stepLimits(2) };
    auto const module = debugged.load("a", R"((module (type $unary (func (param i32) (result i32)))
        (tag $oops)
        (func $throwing (type $unary) (throw $oops))
        (func (export "main") (type $unary)
            (loop $again (try_table (catch $oops $again) (drop (call $throwing (local.get 0)))))
            (local.get 0))))");
    auto const instance = debugged.instantiate(module);
    CHECK(trapOf(debugged.call(instance, "main", 0)) == TrapCode::StepLimitExceeded);
    CHECK(debugged.stops == Stops { "Trap a1:3" });
}

TEST_CASE("DebugTraps.anInterruptDuringUnwindingReportsTheRemainingFrames")
{
    // The poll that meets the interrupt raised at the throw is the one of the 4096th item unwound: two in the
    // throwing frame, whose if is a label, then one in each. $within has them end within a try_table's, so
    // that the poll comes at the item before a frame's.
    constexpr auto Depth = uint32_t { 5'000 };
    struct Row
    {
        std::string_view name;
        std::string_view call;     ///< How a frame calls the next.
        uint32_t instruction = 0;  ///< Its call instruction.
        std::size_t remaining = 0; ///< The frames that stand at the poll.
    };
    auto const dispatch = eachDispatch();
    for (auto const& row: std::to_array<Row>({
             { "at a frame's end",
               "(call $down (i32.sub (local.get 0) (i32.const 1)))",
               8,
               Depth + 1 - 4'094 },
             // Of four items each: the try_table's label, its two clauses, and the frame's.
             { "at a clause",
               R"((try_table (result i32) (catch $other 0) (catch $other 0)
                    (call $down (i32.sub (local.get 0) (i32.const 1)))))",
               9,
               Depth + 1 - 1'024 },
         }))
    {
        CAPTURE(row.name);
        auto debugged = DebuggedGuest { dispatch, { .traps = StopOnTrap::Yes, .throws = StopOnThrow::Yes } };
        auto const module = debugged.load("a",
                                          std::format(R"((module (tag $oops) (tag $other (param i32))
            (func $down (export "main") (param i32) (result i32)
                (if (i32.eqz (local.get 0)) (then (throw $oops)))
                {})))",
                                                      row.call));
        auto const instance = debugged.instantiate(module);
        auto trapped = false;
        debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
            if (guest.reason() == StopReason::Throw)
            {
                CHECK(guest.frames().size() == Depth + 1);
                debugged.store().interrupter()->interrupt();
                return Resume {};
            }
            trapped = true;
            CHECK(guest.trap().value().code == TrapCode::Interrupted);
            CHECK(guest.frames().size() == row.remaining);
            CHECK(std::ranges::all_of(guest.frames(), [&](auto const& frame) {
                return frame.location == module.at(0, row.instruction);
            }));
            return Resume {};
        };
        CHECK(isInterrupted(debugged.call(instance, "main", Depth)));
        CHECK(trapped);
    }
}

TEST_CASE("DebugTraps.terminateIsNotReportedAsATrap")
{
    auto const failures = GENERATE(DebuggedGuest::Failures::PassedOn, DebuggedGuest::Failures::Swallowed);
    auto debugged = DebuggedGuest { eachDispatch(), OnTraps };
    debugged.defineHost({ 1 }, failures);
    auto const module = debugged.load("a", HostCallingGuest);
    auto const instance = debugged.instantiate(module);
    std::ignore = debugged.breakAt(module, 0, 1);
    debugged.resumes = { Resume { ResumeKind::Terminate } };
    CHECK(isInterrupted(debugged.call(instance, "divides", 0)));
    CHECK(debugged.stops == Stops { "Breakpoint a0:1 host a2:1" });
    // The next call's trap is reported again.
    CHECK(trapOf(debugged.call(instance, "calls", 0)).has_value()
          == (failures == DebuggedGuest::Failures::PassedOn));
    CHECK(debugged.stops.back() == "Trap a0:2 host a1:1");
}

TEST_CASE("DebugTraps.aGuestCallInTheHandlerReportsNoTrap")
{
    auto debugged =
        DebuggedGuest { eachDispatch(), { .traps = StopOnTrap::Yes, .throws = StopOnThrow::Yes } };
    auto const module = debugged.load("a", R"((module (tag $oops)
        (func (export "traps") (param i32) (result i32) unreachable)
        (func (export "throws") (param i32) (result i32) (throw $oops))))");
    auto const instance = debugged.instantiate(module);
    debugged.intercept = [&](PausedGuest&) -> std::optional<Resume> {
        CHECK(trapOf(debugged.call(instance, "traps", 0)) == TrapCode::Unreachable);
        CHECK_FALSE(debugged.call(instance, "throws", 0).has_value());
        return std::nullopt;
    };
    CHECK(trapOf(debugged.call(instance, "traps", 0)) == TrapCode::Unreachable);
    CHECK_FALSE(debugged.call(instance, "throws", 0).has_value());
    CHECK(debugged.stops == Stops { "Trap a0:0", "Throw a1:0" });
}

TEST_CASE("DebugTraps.stopsAtThrowBeforeUnwinding")
{
    // "a" exports its tag to "b", which throws it to "a"'s handler and has its clean-up throw it on. An
    // exception's reference comes to throw_ref from an operand, and from a local.
    auto debugged = DebuggedGuest { eachDispatch(), OnThrows };
    auto const throwing = debugged.load("b", R"((module (type $unary (func (param i32) (result i32)))
        (tag $own (export "own") (param i32))
        (tag $shared (export "shared") (param i32))
        (func $throwing (type $unary) (throw $shared (local.get 0)))
        (func (export "throwing") (type $unary) (local $caught exnref)
            (block $cleanUp (result exnref)
                (return (try_table (result i32) (catch_all_ref $cleanUp) (call $throwing (local.get 0)))))
            local.set $caught
            (throw_ref (local.get $caught)))
        (func (export "other") (type $unary)
            (block $cleanUp (result exnref)
                (try_table (catch_all_ref $cleanUp) (throw $own (local.get 0)))
                unreachable)
            throw_ref)))");
    auto const provider = debugged.instantiate(throwing);
    for (auto const* const name: { "throwing", "other" })
        debugged.imports.define("b", name, provider.function(name).value());
    debugged.imports.define("b", "shared", provider.tag("shared").value());
    auto const catching = debugged.load("a", R"((module (type $unary (func (param i32) (result i32)))
        (import "b" "throwing" (func $throwing (type $unary)))
        (import "b" "other" (func $other (type $unary)))
        (tag $shared (export "shared") (import "b" "shared") (param i32))
        (func (export "main") (type $unary)
            (block $caught (result i32)
                (try_table (result i32) (catch $shared $caught) (call $throwing (local.get 0)))))
        (func (export "other") (type $unary)
            (block $caught (try_table (catch_all $caught) (drop (call $other (local.get 0)))))
            (local.get 0))
        (func (export "throws") (type $unary) (throw $shared (local.get 0)))))");
    auto const instance = debugged.instantiate(catching);
    auto thrown = std::vector<ThrownException> {};
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        CHECK_FALSE(guest.trap().has_value());
        CHECK_FALSE(guest.breakpoint().has_value());
        thrown.push_back(guest.thrown().value());
        return std::nullopt;
    };
    auto const shared = instance.tag("shared").value().address();
    auto const own = provider.tag("own").value().address();
    CHECK(shared == provider.tag("shared").value().address());
    CHECK(shared != own);

    CHECK(debugged.call(instance, "main", 7) == 7U);
    CHECK(debugged.stops == Stops { "Throw b0:1 b1:3 a0:3", "Throw b1:9 a0:3" });
    CHECK(debugged.call(instance, "other", 7) == 7U);
    CHECK_FALSE(debugged.call(instance, "throws", 7).has_value());
    CHECK(thrown
          == std::vector { ThrownException { ThrowInstruction::Throw, shared },
                           ThrownException { ThrowInstruction::ThrowRef, shared },
                           ThrownException { ThrowInstruction::Throw, own },
                           ThrownException { ThrowInstruction::ThrowRef, own },
                           ThrownException { ThrowInstruction::Throw, shared } });
}

TEST_CASE("DebugTraps.aThrowGoesOnAsAnswered")
{
    // 0: throw. 1: block, try_table, call, end, end, local.get, end.
    auto debugged = DebuggedGuest { eachDispatch(), OnThrows };
    auto const module = debugged.load("a", R"((module (tag $oops)
        (func $throwing (throw $oops))
        (func (export "main") (param i32) (result i32)
            (block $caught (try_table (catch $oops $caught) (call $throwing)))
            (local.get 0))))");
    auto const instance = debugged.instantiate(module);
    SECTION("a step stops where it is caught")
    {
        debugged.resumes = { Resume { ResumeKind::StepOver } };
        CHECK(debugged.call(instance, "main", 7) == 7U);
        CHECK(debugged.stops == Stops { "Throw a0:0 a1:2", "Step a1:5" });
    }
    SECTION("a step over the call that throws stops there, and goes on by Proceed")
    {
        std::ignore = debugged.breakAt(module, 1, 2);
        debugged.resumes = { Resume { ResumeKind::StepOver }, Resume { ResumeKind::Proceed } };
        CHECK(debugged.call(instance, "main", 7) == 7U);
        CHECK(debugged.stops == Stops { "Breakpoint a1:2", "Throw a0:0 a1:2", "Step a1:5" });
    }
    SECTION("in every instance of the module")
    {
        auto const second = debugged.instantiate(module);
        CHECK(debugged.call(second, "main", 7) == 7U);
        CHECK(debugged.call(instance, "main", 7) == 7U);
        CHECK(debugged.stops == Stops { "Throw a0:0 a1:2", "Throw a0:0 a1:2" });
    }
    SECTION("terminated, nothing is thrown")
    {
        debugged.resumes = { Resume { ResumeKind::Terminate } };
        CHECK(isInterrupted(debugged.call(instance, "main", 7)));
        CHECK(debugged.stops.size() == 1);
    }
}

TEST_CASE("DebugTraps.aNullThrowRefIsATrapNotAThrow")
{
    auto debugged =
        DebuggedGuest { eachDispatch(), { .traps = StopOnTrap::Yes, .throws = StopOnThrow::Yes } };
    auto const module = debugged.load("a", R"((module
        (func (export "constant") (param i32) (result i32) (throw_ref (ref.null exn)))
        (func (export "local") (param i32) (result i32) (local $none exnref) (throw_ref (local.get $none)))))");
    auto const instance = debugged.instantiate(module);
    CHECK(trapOf(debugged.call(instance, "constant", 0)) == TrapCode::NullExceptionReference);
    CHECK(trapOf(debugged.call(instance, "local", 0)) == TrapCode::NullExceptionReference);
    CHECK(debugged.stops == Stops { "Trap a0:1", "Trap a1:1" });
}

namespace
{

/// Function 0 throws at its first instruction, function 1, "nop", at its second.
constexpr auto ThrowingGuest = std::string_view { R"((module (tag $oops)
    (func (export "main") (param i32) (result i32) (throw $oops))
    (func (export "nop") (param i32) (result i32) nop (throw $oops))))" };

} // namespace

TEST_CASE("DebugTraps.aThrowIsReportedAfterABreakpointAndBeforeTheRest")
{
    auto const proceed = Resume { ResumeKind::Proceed };
    auto debugged =
        DebuggedGuest { eachDispatch(), { .entry = StopAtEntry::Yes, .throws = StopOnThrow::Yes } };
    auto const module = debugged.load("a", ThrowingGuest);
    auto const instance = debugged.instantiate(module);
    SECTION("at an entry")
    {
        std::ignore = debugged.breakAt(module, 0, 0);
        debugged.debugger().requestPause();
        debugged.resumes = { proceed, proceed, proceed, proceed };
        CHECK_FALSE(debugged.call(instance, "main", 0).has_value());
        CHECK(debugged.stops == Stops { "Breakpoint a0:0", "Throw a0:0", "Entry a0:0", "Pause a0:0" });
    }
    SECTION("at a step's end")
    {
        debugged.resumes = { Resume { ResumeKind::StepOver }, proceed, proceed };
        CHECK_FALSE(debugged.call(instance, "nop", 0).has_value());
        CHECK(debugged.stops == Stops { "Entry a1:0", "Throw a1:1", "Step a1:1" });
    }
    SECTION("once, where it is answered otherwise")
    {
        debugged.resumes = { Resume { ResumeKind::StepOver } };
        CHECK_FALSE(debugged.call(instance, "nop", 0).has_value());
        CHECK(debugged.stops == Stops { "Entry a1:0", "Throw a1:1" });
    }
}

TEST_CASE("DebugTraps.throwsStopApartFromBreakpoints")
{
    auto debugged = DebuggedGuest { eachDispatch(), OnThrows };
    auto const module = debugged.load("a", ThrowingGuest);
    auto const throwing = Stops { "Throw a0:0" };
    auto const checkStops = [&](isoline::api::Instance const& instance, Stops const& expected) {
        debugged.stops.clear();
        CHECK_FALSE(debugged.call(instance, "main", 0).has_value());
        CHECK(debugged.stops == expected);
    };
    // Set and cleared before the module has an instance, and after.
    auto const early = debugged.breakAt(module, 0, 0);
    auto const cleared = debugged.breakAt(module, 1, 1);
    CHECK(debugged.debugger().clearBreakpoint(cleared).has_value());
    auto const instance = debugged.instantiate(module);
    checkStops(instance, { "Breakpoint a0:0" });
    CHECK(debugged.debugger().clearBreakpoint(early).has_value());
    checkStops(instance, throwing);
    CHECK_FALSE(debugged.call(instance, "nop", 0).has_value());
    CHECK(debugged.stops == Stops { "Throw a0:0", "Throw a1:1" });

    // Another instruction's breakpoint is cleared as ever.
    auto const other = debugged.breakAt(module, 1, 0);
    CHECK(debugged.debugger().clearBreakpoint(other).has_value());
    debugged.stops.clear();
    CHECK_FALSE(debugged.call(instance, "nop", 0).has_value());
    CHECK(debugged.stops == Stops { "Throw a1:1" });

    // And in a later store, which finds the module known by a breakpoint, or not at all.
    auto const kept = debugged.breakAt(module, 1, 0);
    debugged.openStore();
    checkStops(debugged.instantiate(module), throwing);
    CHECK(debugged.debugger().clearBreakpoint(kept).has_value());
    debugged.openStore();
    checkStops(debugged.instantiate(module), throwing);
}

TEST_CASE("DebugTraps.noReportUnlessAskedFor")
{
    auto const [options, expected] = GENERATE(table<DebuggerOptions, Stops>({
        { DebuggerOptions {}, Stops {} },
        { OnTraps, Stops { "Trap a0:0" } },
        { OnThrows, Stops { "Throw a1:0" } },
    }));
    auto debugged = DebuggedGuest { eachDispatch(), options };
    auto const module = debugged.load("a", R"((module (tag $oops)
        (func (export "traps") (param i32) (result i32) unreachable)
        (func (export "throws") (param i32) (result i32) (throw $oops))))");
    auto const instance = debugged.instantiate(module);
    CHECK(trapOf(debugged.call(instance, "traps", 0)) == TrapCode::Unreachable);
    CHECK_FALSE(debugged.call(instance, "throws", 0).has_value());
    CHECK(debugged.stops == expected);
}
