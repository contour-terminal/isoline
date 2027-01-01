// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Roots.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/debug/testing/DebuggedGuest.hpp>
#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/HostCall.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Store.hpp>

// Guest functions a debugger's client calls while the guest is paused, under every dispatch. A guest stops at
// its nops, those in the functions called included, which must not stop it.

using isoline::api::CallError;
using isoline::api::CallFailure;
using isoline::api::ForeignHandle;
using isoline::api::I32;
using isoline::api::I64;
using isoline::api::Limit;
using isoline::api::MismatchKind;
using isoline::api::Ref;
using isoline::api::RootScope;
using isoline::api::StoreLimits;
using isoline::api::Trap;
using isoline::api::TrapCode;
using isoline::api::UncaughtException;
using isoline::api::Value;
using isoline::api::ValueMismatch;
using isoline::api::testing::runtimeOf;
using isoline::debug::BorrowedException;
using isoline::debug::CallRefusal;
using isoline::debug::DebugError;
using isoline::debug::DebuggerOptions;
using isoline::debug::DebugValue;
using isoline::debug::PausedGuest;
using isoline::debug::Resume;
using isoline::debug::ResumeKind;
using isoline::debug::StepBudget;
using isoline::debug::StopAtEntry;
using isoline::debug::StopOnThrow;
using isoline::debug::StopOnTrap;
using isoline::debug::StopReason;
using isoline::debug::testing::DebuggedGuest;
using isoline::debug::testing::isInterrupted;
using isoline::debug::testing::NamedModule;
using isoline::interpreter::Dispatch;
namespace binary = isoline::binary;
namespace runtime = isoline::runtime;

namespace
{

using Outcome = std::expected<uint32_t, CallError>;

/// Steps enough for every call here that ends by itself.
constexpr auto Ample = StepBudget { .steps = 100'000 };

/// The dispatches this build compiled, one per run of the calling test case.
[[nodiscard]] Dispatch eachDispatch()
{
    return GENERATE(from_range(isoline::api::availableDispatches()));
}

/// Sets a breakpoint at every nop of @p module.
void breakAtNops(DebuggedGuest& debugged, NamedModule const& module)
{
    for (auto const codeIndex:
         std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(module.decoded.code.size())))
    {
        auto const& body = module.decoded.code[codeIndex].body;
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(body.size())))
            if (body[index].opcode == binary::Opcode::Nop)
                std::ignore = debugged.breakAt(module, codeIndex, index);
    }
}

/// Calls the export "main" of @p wat, its store's first instance, with @p argument, and has @p handle answer
/// each stop, of which there must be @p stops.
/// @return How it ended.
[[nodiscard]] Outcome runMain(DebuggedGuest& debugged,
                              std::string_view wat,
                              uint32_t argument,
                              std::size_t stops,
                              std::function<void(PausedGuest&)> const& handle)
{
    auto const module = debugged.load("a", wat);
    auto const instance = debugged.instantiate(module);
    breakAtNops(debugged, module);
    auto seen = std::size_t { 0 };
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        ++seen;
        handle(guest);
        return Resume {};
    };
    auto outcome = debugged.call(instance, "main", argument);
    CHECK(seen == stops);
    debugged.intercept = {};
    return outcome;
}

/// Calls function @p index of the store's first instance while @p guest is paused, with @p args, for one
/// result.
/// @return The result, or how it failed.
[[nodiscard]] std::expected<Value, CallError> evaluate(PausedGuest& guest,
                                                       uint32_t index,
                                                       std::vector<Value> const& args,
                                                       StepBudget budget = Ample)
{
    auto const function = guest.function(0, index);
    REQUIRE(function.has_value());
    auto results = std::array<Value, 1> {};
    return guest.call(*function, args, results, budget).transform([&] { return results[0]; });
}

/// evaluate() of a function of one i32 to one i32.
[[nodiscard]] Outcome evaluate(PausedGuest& guest,
                               uint32_t index,
                               uint32_t argument,
                               StepBudget budget = Ample)
{
    return evaluate(guest, index, std::vector { Value { I32 { argument } } }, budget)
        .transform([](Value const& value) { return std::get<I32>(value).bits; });
}

/// The trap @p outcome is; none where it is anything else.
template <typename T>
[[nodiscard]] std::optional<TrapCode> trapOf(std::expected<T, CallError> const& outcome)
{
    if (outcome.has_value())
        return std::nullopt;
    auto const* const trap = std::get_if<Trap>(&outcome.error().detail);
    return trap == nullptr ? std::nullopt : std::optional { trap->code };
}

/// The exception @p outcome is (REQUIRE).
template <typename T>
[[nodiscard]] UncaughtException uncaught(std::expected<T, CallError> const& outcome)
{
    REQUIRE_FALSE(outcome.has_value());
    REQUIRE(outcome.error().failure() == CallFailure::UncaughtException);
    return std::get<UncaughtException>(outcome.error().detail);
}

/// The mismatch @p outcome is (REQUIRE).
template <typename T, std::derived_from<CallError> E>
[[nodiscard]] ValueMismatch mismatchOf(std::expected<T, E> const& outcome)
{
    REQUIRE_FALSE(outcome.has_value());
    REQUIRE(outcome.error().failure() == CallFailure::ArgumentMismatch);
    return std::get<ValueMismatch>(outcome.error().detail);
}

/// The error @p outcome is; none where it is a value.
template <typename T>
[[nodiscard]] std::optional<DebugError> errorOf(std::expected<T, DebugError> const& outcome)
{
    return outcome.has_value() ? std::nullopt : std::optional { outcome.error() };
}

/// The plain value @p value is (REQUIRE).
[[nodiscard]] Value plain(DebugValue const& value)
{
    REQUIRE(std::holds_alternative<Value>(value));
    return std::get<Value>(value);
}

/// Field 0 of the struct @p value is, an i32 (REQUIRE).
[[nodiscard]] uint32_t boxed(PausedGuest& guest, Value const& value)
{
    REQUIRE(std::holds_alternative<Ref>(value));
    auto const field = guest.store().structGet(std::get<Ref>(value), 0);
    REQUIRE(field.has_value());
    return std::get<I32>(*field).bits;
}

/// Where @p guest stands, as text. PausedGuest::frames() keeps the first list it makes, so a test that means
/// the engine's own positions after a call asks only after it.
[[nodiscard]] std::string framesOf(DebuggedGuest const& debugged, PausedGuest const& guest)
{
    auto text = std::string {};
    for (auto const& frame: guest.frames())
        text += (text.empty() ? "" : " ") + debugged.textOf(guest, frame);
    return text;
}

/// Defines the import "host" @p name of @p debugged, of type (i32) -> (i32), as @p function, which gives back
/// its argument.
void defineHost(DebuggedGuest& debugged,
                std::string name,
                std::function<std::expected<void, runtime::Abrupt>(runtime::HostContext&)> function)
{
    debugged.imports.define(
        "host",
        std::move(name),
        binary::FuncType { .params = { binary::I32 }, .results = { binary::I32 } },
        runtime::makeHostFunction([function = std::move(function)](runtime::HostContext& context,
                                                                   std::span<runtime::Value const> args,
                                                                   std::span<runtime::Value> results) noexcept
                                      -> std::expected<void, runtime::Abrupt> {
            results[0] = args[0];
            return function(context);
        }));
}

} // namespace

TEST_CASE("DebugCalls.callsAnUnexportedFunction")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto other = DebuggedGuest { eachDispatch() };
    auto const foreign =
        other.instantiate(other.load("b", R"((module (func (export "main") (param i32) (result i32)
            (local.get 0))))"));
    defineHost(debugged, "same", [](auto&) -> std::expected<void, runtime::Abrupt> { return {}; });
    auto const outcome =
        runMain(debugged,
                R"((module (type $unary (func (param i32) (result i32)))
                    (import "host" "same" (func (type $unary)))
                    (func (export "main") (type $unary) nop (local.get 0))
                    (func (param i32 i64) (result i64 i32) (local.get 1) (local.get 0))))",
                3,
                1,
                [&](PausedGuest& guest) {
                    auto const swap = guest.function(guest.frames()[0].instance, 2);
                    REQUIRE(swap.has_value());
                    CHECK(swap->type().params.size() == 2);
                    auto const args = std::array { Value { I32 { 4 } }, Value { I64 { 5 } } };
                    auto results = std::array<Value, 2> {};
                    CHECK(guest.call(*swap, args, results, Ample).has_value());
                    CHECK(results == std::array { Value { I64 { 5 } }, Value { I32 { 4 } } });
                    // An imported one is a function of the instance as any other.
                    CHECK(evaluate(guest, 0, 6) == 6U);

                    CHECK(errorOf(guest.function(0, 3)) == DebugError::NoSuchEntity);
                    CHECK(errorOf(guest.function(1, 0)) == DebugError::NoSuchInstance);
                    CHECK(mismatchOf(guest.call(*swap, std::span { args }.first(1), results, Ample)).kind
                          == MismatchKind::Count);
                    CHECK(mismatchOf(evaluate(guest, 1, { Value { I64 { 1 } } })).kind == MismatchKind::Kind);
                    auto const refused = guest.call(*foreign.function("main"),
                                                    std::span { args }.first(1),
                                                    std::span { results }.first(1),
                                                    Ample);
                    REQUIRE_FALSE(refused.has_value());
                    CHECK(std::holds_alternative<ForeignHandle>(refused.error().detail));
                });
    CHECK(outcome == 3U);
}

TEST_CASE("DebugCalls.refusesAReaderOfContextSlotsWithoutAThread")
{
    // Where no component thread runs, nobody's context slots are there to read: a function whose code reaches
    // `context.get` is refused, however it does, and every other one is called (#576).
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const access = runtime::ContextSlotAccess { .direction = runtime::ContextSlotDirection::Get,
                                                     .width = runtime::ContextSlotWidth::Bits32,
                                                     .slot = 0 };
    debugged.imports.define(
        "host", "get", runtime::contextSlotType(access), runtime::makeContextSlotFunction(access));
    struct Row
    {
        std::string_view name;
        std::string_view wat;      ///< Its last function returns slot 0, or 5 where it reads none.
        CallRefusal withoutThread; ///< Whether it is refused while no thread runs.
    };
    auto const rows = std::to_array<Row>({
        { "itself",
          R"((module (import "host" "get" (func $get (result i32))) (table (export "table") 1 funcref)
              (elem (i32.const 0) $reads)
              (global (export "global") (mut funcref) (ref.func $reads))
              (func $reads (export "reads") (result i32) (call $get))))",
          CallRefusal::NoThread },
        { "the built-in", R"((module (import "host" "get" (func (result i32)))))", CallRefusal::NoThread },
        { "by an import",
          R"((module (import "0" "reads" (func $reads (result i32)))
              (func (result i32) (call $reads))))",
          CallRefusal::NoThread },
        { "by a table",
          R"((module (import "0" "table" (table 1 funcref))
              (func (result i32) (call_indirect (result i32) (i32.const 0)))))",
          CallRefusal::NoThread },
        { "by a global",
          R"((module (import "0" "global" (global $g (mut funcref)))
              (table 1 funcref)
              (func (result i32) (table.set (i32.const 0) (global.get $g))
                (call_indirect (result i32) (i32.const 0)))))",
          CallRefusal::NoThread },
        { "never", R"((module (table 1 funcref) (func (result i32) (i32.const 5))))", CallRefusal::None },
    });
    // Each row's instance has the row's index.
    for (auto const& row: rows)
    {
        auto const instance = debugged.instantiate(debugged.load(std::string { row.name }, row.wat));
        if (&row != &rows.front())
            continue;
        debugged.imports.define("0", "reads", instance, "reads");
        debugged.imports.define("0", "table", instance, "table");
        debugged.imports.define("0", "global", instance, "global");
    }
    auto slots = std::array<uint64_t, runtime::ContextSlotCount> { 7, 0 };
    auto const main = debugged.load("main", R"((module (func (export "main") (param i32) (result i32)
        nop (local.get 0))))");
    auto const instance = debugged.instantiate(main);
    breakAtNops(debugged, main);
    auto stops = 0;
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        ++stops;
        for (auto const isRunning: { false, true })
        {
            runtimeOf(guest.store()).setContextSlots(isRunning ? slots.data() : nullptr);
            for (auto const [index, row]: core::views::enumerate(rows))
            {
                CAPTURE(row.name, isRunning);
                auto const at = static_cast<uint32_t>(index);
                // The last function of the instance.
                auto function = guest.function(at, 0);
                for (auto next = uint32_t { 1 }; auto const later = guest.function(at, next); ++next)
                    function = later;
                REQUIRE(function.has_value());
                auto results = std::array<Value, 1> {};
                auto const called = guest.call(*function, {}, results, Ample);
                if (isRunning || row.withoutThread == CallRefusal::None)
                {
                    REQUIRE(called.has_value());
                    CHECK(results[0]
                          == Value { I32 { row.withoutThread == CallRefusal::NoThread ? 7U : 5U } });
                    continue;
                }
                REQUIRE_FALSE(called.has_value());
                CHECK(called.error().refusal == row.withoutThread);
                CHECK(trapOf(std::expected<void, CallError> { std::unexpected { called.error() } })
                      == TrapCode::WaitNotAllowed);
            }
        }
        runtimeOf(guest.store()).setContextSlots(nullptr);
        return Resume {};
    };
    CHECK(debugged.call(instance, "main", 3) == 3U);
    CHECK(stops == 1);
    debugged.intercept = {};
}

TEST_CASE("DebugCalls.refusesAReaderOfContextSlotsGivenAsAnArgument")
{
    // As above, of a function whose instance leads to no reader, but which is given one to call.
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const access = runtime::ContextSlotAccess { .direction = runtime::ContextSlotDirection::Get,
                                                     .width = runtime::ContextSlotWidth::Bits32,
                                                     .slot = 0 };
    debugged.imports.define(
        "host", "get", runtime::contextSlotType(access), runtime::makeContextSlotFunction(access));
    std::ignore = debugged.instantiate(debugged.load("reader",
                                                     R"((module (import "host" "get" (func $get (result i32)))
                          (func (result i32) (call $get))))"));
    auto const main = debugged.load("main",
                                    R"((module (type $getter (func (result i32)))
        (func (export "main") (param i32) (result i32) nop (local.get 0))
        (func (param funcref) (result i32) (call_ref $getter (ref.cast (ref $getter) (local.get 0))))
        (func (result i32) (i32.const 5))))");
    auto const instance = debugged.instantiate(main);
    breakAtNops(debugged, main);
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        auto const calls = guest.function(1, 1);
        REQUIRE(calls.has_value());
        auto const callOf = [&](uint32_t ofInstance, uint32_t index) {
            auto const given = guest.function(ofInstance, index);
            REQUIRE(given.has_value());
            auto const args = std::array { Value { Ref { .kind = runtime::RefKind::Func,
                                                         .heap = binary::FuncRef.heap,
                                                         .address = given->address() } } };
            auto results = std::array<Value, 1> {};
            return guest.call(*calls, args, results, Ample).transform([&] { return results[0]; });
        };
        CHECK(callOf(1, 2) == Value { I32 { 5 } });
        auto const refused = callOf(0, 1);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().refusal == CallRefusal::NoThread);
        // A reference this store cannot hold is the call's own to refuse.
        auto const foreign = std::array { Value {
            Ref { .kind = runtime::RefKind::Func, .heap = binary::FuncRef.heap, .address = 1'000'000 } } };
        auto results = std::array<Value, 1> {};
        auto const mismatched = guest.call(*calls, foreign, results, Ample);
        REQUIRE_FALSE(mismatched.has_value());
        CHECK(mismatched.error().refusal == CallRefusal::None);
        auto const* const mismatch = std::get_if<runtime::ValueMismatch>(&mismatched.error().detail);
        REQUIRE(mismatch != nullptr);
        CHECK(mismatch->kind == runtime::MismatchKind::ForeignReference);
        return Resume {};
    };
    CHECK(debugged.call(instance, "main", 3) == 3U);
    debugged.intercept = {};
}

namespace
{

/// Every way a client may run guest code from its handler, by what it does at a stop.
struct Route
{
    std::string_view name;
    std::function<void(DebuggedGuest&, PausedGuest&)> take;
    /// Whether the paused call's steps are left alone.
    enum class Charges : uint8_t
    {
        Nothing,
        ThePausedCall,
    } charges = Charges::Nothing;
};

/// The functions of RouteGuest, by index.
constexpr auto EvaluateThroughHost = uint32_t { 1 };
constexpr auto Evaluated = uint32_t { 2 };
constexpr auto Inner = uint32_t { 3 };

/// Its main calls $inner through a host function that swallows failures; $inner throws and catches. Function
/// $evaluated traps, throws, or returns, by its argument. All have a breakpoint.
constexpr auto RouteGuest = std::string_view { R"((module (type $unary (func (param i32) (result i32)))
    (import "host" "call" (func $host (type $unary)))
    (import "host" "evaluate" (func (type $unary)))
    (tag $oops)
    (func $evaluated (export "evaluated") (type $unary)
        nop
        (if (i32.eq (local.get 0) (i32.const 1)) (then unreachable))
        (if (i32.eq (local.get 0) (i32.const 2)) (then (throw $oops)))
        (i32.add (local.get 0) (i32.const 7)))
    (func $inner (type $unary)
        nop
        (block $caught (try_table (catch $oops $caught) (throw $oops)))
        (local.get 0))
    (func (export "main") (type $unary)
        nop
        (call $host (local.get 0))
        nop
        (i32.add (i32.const 1)))))" };

/// Checks how $evaluated ends for each argument, called by @p call.
template <typename Call>
void checkEvaluated(Call const& call)
{
    CHECK(call(0) == 7U);
    CHECK(trapOf(call(1)) == TrapCode::Unreachable);
    CHECK(uncaught(call(2)).payload.empty());
}

[[nodiscard]] std::vector<Route> const& routes()
{
    static auto const all = std::vector<Route> {
        { .name = "PausedGuest::call()",
          .take =
              [](DebuggedGuest&, PausedGuest& guest) {
                  checkEvaluated([&](uint32_t argument) { return evaluate(guest, Evaluated, argument); });
              } },
        { .name = "through a host function",
          .take =
              [](DebuggedGuest&, PausedGuest& guest) {
                  checkEvaluated(
                      [&](uint32_t argument) { return evaluate(guest, EvaluateThroughHost, argument); });
              } },
        { .name = "the store",
          .take =
              [](DebuggedGuest& debugged, PausedGuest& guest) {
                  checkEvaluated([&](uint32_t argument) -> Outcome {
                      auto const args = std::array { Value { I32 { argument } } };
                      auto results = std::array<Value, 1> {};
                      return debugged.store()
                          .call(guest.function(0, Evaluated).value(), args, results)
                          .transform([&] { return std::get<I32>(results[0]).bits; });
                  });
              },
          .charges = Route::Charges::ThePausedCall },
        { .name = "a start function",
          .take =
              [](DebuggedGuest& debugged, PausedGuest&) {
                  auto const module = debugged.load("s", R"((module (func $start nop nop) (start $start)))");
                  std::ignore = debugged.breakAt(module, 0, 0);
                  std::ignore = debugged.instantiate(module);
              },
          .charges = Route::Charges::ThePausedCall },
    };
    return all;
}

/// What a run of RouteGuest shows.
struct Shown
{
    std::vector<std::string> stops;
    Outcome outcome;
    uint64_t steps = 0;
};

/// Runs RouteGuest, every reason to stop asked for, its stops answered by @p resumes. At each, a pause is
/// requested where @p isPauseRequestedAt says so, and @p take called, if set.
[[nodiscard]] Shown runRoutes(Dispatch dispatch,
                              std::deque<Resume> const& resumes,
                              std::function<bool(std::size_t)> const& isPauseRequestedAt,
                              std::function<void(DebuggedGuest&, PausedGuest&)> const& take)
{
    auto debugged =
        DebuggedGuest { dispatch,
                        { .entry = StopAtEntry::Yes, .traps = StopOnTrap::Yes, .throws = StopOnThrow::Yes } };
    debugged.defineHost({ Inner }, DebuggedGuest::Failures::Swallowed);
    debugged.imports.define(
        "host",
        "evaluate",
        binary::FuncType { .params = { binary::I32 }, .results = { binary::I32 } },
        runtime::makeHostFunction(
            [&store = runtimeOf(debugged.store())](
                runtime::HostContext& context,
                std::span<runtime::Value const> args,
                std::span<runtime::Value> results) noexcept -> std::expected<void, runtime::Abrupt> {
                return context.invoke(store.moduleInstance(0).functions.at(Evaluated), args, results);
            }));
    auto const module = debugged.load("a", RouteGuest);
    auto const instance = debugged.instantiate(module);
    breakAtNops(debugged, module);
    debugged.resumes = resumes;
    auto stop = std::size_t { 0 };
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        if (isPauseRequestedAt(stop++))
            debugged.debugger().requestPause();
        if (take)
            take(debugged, guest);
        return std::nullopt;
    };
    auto outcome = debugged.call(instance, "main", 20);
    return Shown { .stops = std::move(debugged.stops),
                   .outcome = std::move(outcome),
                   .steps = debugged.store().used(Limit::Steps) };
}

/// @p count times @p kind.
[[nodiscard]] std::deque<Resume> repeated(ResumeKind kind, std::size_t count)
{
    return std::deque<Resume>(count, Resume { .kind = kind });
}

} // namespace

TEST_CASE("DebugCalls.ignoresBreakpointsAndSteps")
{
    auto const dispatch = eachDispatch();
    auto const route = GENERATE(range(std::size_t { 0 }, routes().size()));
    CAPTURE(routes()[route].name);
    auto const shown = runRoutes(
        dispatch, repeated(ResumeKind::Continue, 9), [](std::size_t) { return false; }, routes()[route].take);
    CHECK(shown.stops
          == std::vector<std::string> {
              "Breakpoint a2:0", "Breakpoint a1:0 host a2:2", "Throw a1:3 host a2:2", "Breakpoint a2:3" });
    CHECK(shown.outcome == 21U);
}

TEST_CASE("DebugCalls.everyRouteLeavesTheGuestAsItWas")
{
    // Whatever the client evaluates at every stop, the guest stops where it does without, ends as it does,
    // and, where the calls have a budget of their own, takes as many steps.
    auto const dispatch = eachDispatch();
    auto const& route = routes()[GENERATE(range(std::size_t { 0 }, routes().size()))];
    CAPTURE(route.name);
    auto const step = Resume { .kind = ResumeKind::StepOver };
    auto const proceed = Resume { .kind = ResumeKind::Proceed };
    auto const terminate = Resume { .kind = ResumeKind::Terminate };
    auto const scripts = std::vector<std::deque<Resume>> {
        repeated(ResumeKind::StepIn, 40),
        repeated(ResumeKind::StepOver, 40),
        repeated(ResumeKind::StepOut, 40),
        repeated(ResumeKind::Proceed, 40),
        { step, step, proceed, proceed, step }, // passes over $inner's stops with the step in progress
        { terminate },
        { Resume {}, terminate },            // in $inner, whose failure the host function swallows
        { Resume {}, Resume {}, terminate }, // before its throw
    };
    auto const& script = scripts[GENERATE_REF(range(std::size_t { 0 }, scripts.size()))];
    CAPTURE(script.size(), std::to_underlying(script.back().kind));
    auto const isPaused = GENERATE(
        as<std::function<bool(std::size_t)>> {},
        [](std::size_t) { return false; },
        [](std::size_t stop) { return stop < 2; });
    auto const expected = runRoutes(dispatch, script, isPaused, {});
    auto const shown = runRoutes(dispatch, script, isPaused, route.take);
    CHECK(shown.stops == expected.stops);
    CHECK(shown.outcome == expected.outcome);
    CHECK((shown.steps == expected.steps) == (route.charges == Route::Charges::Nothing));
}

TEST_CASE("DebugCalls.aStepSetBeforeTheStopIsNotDisturbed")
{
    // The step over the call goes on past the breakpoint in the callee, where the client evaluates the same
    // functions, deeper and shallower than the frame that steps.
    auto const kind = GENERATE(ResumeKind::StepOver, ResumeKind::StepOut);
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const module = debugged.load("a", R"((module (type $unary (func (param i32) (result i32)))
        (func $leaf (type $unary) nop (local.get 0))
        (func $middle (type $unary) nop (call $leaf (local.get 0)) (drop) (local.get 0))
        (func (export "main") (type $unary) (call $middle (local.get 0)) (drop) (local.get 0))))");
    auto const instance = debugged.instantiate(module);
    std::ignore = debugged.breakAt(module, 0, 0);
    std::ignore = debugged.breakAt(module, 1, 0);
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        CHECK(evaluate(guest, 0, 1) == 1U);
        CHECK(evaluate(guest, 2, 2) == 2U);
        return std::nullopt;
    };
    auto const step = Resume { .kind = ResumeKind::StepOver };
    debugged.resumes = { step, step, { .kind = kind }, { .kind = ResumeKind::Proceed } };
    CHECK(debugged.call(instance, "main", 5) == 5U);
    CHECK(debugged.stops
          == std::vector<std::string> { "Breakpoint a1:0 a2:1",
                                        "Step a1:1 a2:1",
                                        "Step a1:2 a2:1",
                                        "Breakpoint a0:0 a1:2 a2:1",
                                        kind == ResumeKind::StepOver ? "Step a1:3 a2:1" : "Step a2:2" });
}

TEST_CASE("DebugCalls.returnsATrapAndTheGuestGoesOn")
{
    auto debugged = DebuggedGuest { eachDispatch(), { .traps = StopOnTrap::Yes } };
    defineHost(debugged, "fail", [](auto&) -> std::expected<void, runtime::Abrupt> {
        return std::unexpected { runtime::Abrupt { runtime::HostFailure {
            .kind = runtime::HostFailureKind::Embedder, .code = 17, .mismatch = {} } } };
    });
    auto const outcome =
        runMain(debugged,
                R"((module (type $unary (func (param i32) (result i32)))
                    (import "host" "fail" (func $fail (type $unary)))
                    (func (type $unary) (i32.div_u (i32.const 1) (local.get 0)))
                    (func (type $unary) (call $fail (call 1 (i32.const 1))))
                    (func (export "main") (type $unary) (i32.const 40) nop (i32.add (local.get 0)))))",
                2,
                1,
                [&](PausedGuest& guest) {
                    CHECK(trapOf(evaluate(guest, 1, 0)) == TrapCode::IntegerDivideByZero);
                    auto const failed = evaluate(guest, 2, 0);
                    REQUIRE_FALSE(failed.has_value());
                    CHECK(std::get<runtime::HostFailure>(failed.error().detail).code == 17);
                    CHECK(evaluate(guest, 1, 1) == 1U);
                    CHECK(framesOf(debugged, guest) == "a2:1");
                    CHECK(guest.locals(0).value() == std::vector<DebugValue> { Value { I32 { 2 } } });
                    CHECK(guest.operands(0).value() == std::vector<DebugValue> { Value { I32 { 40 } } });
                });
    CHECK(outcome == 42U);
}

namespace
{
/// Functions that throw: 0 an $oops of its argument and a box of it; 1 an $outer of one 0 threw. 2 gives such
/// an exception, 3 whether what it is given is null, and 4 a box. Its main holds two exceptions at once.
constexpr auto ThrowingGuest = std::string_view { R"((module (type $box (struct (field i32)))
    (type $unary (func (param i32) (result i32)))
    (tag $oops (export "oops") (param i32 (ref $box)))
    (tag $outer (export "outer") (param exnref))
    (func $throws (type $unary) (throw $oops (local.get 0) (struct.new $box (local.get 0))))
    (func $wraps (type $unary) (throw $outer (call $gives (local.get 0))))
    (func $gives (param i32) (result exnref)
        (block $caught (result exnref)
            (try_table (catch_all_ref $caught) (drop (call $throws (local.get 0))))
            (unreachable)))
    (func (param exnref) (result i32) (ref.is_null (local.get 0)))
    (func (param i32) (result (ref $box)) (struct.new $box (local.get 0)))
    (func (export "main") (type $unary) (local exnref exnref)
        nop
        (local.set 1 (call $gives (i32.const 1)))
        (local.set 2 (call $gives (i32.const 2)))
        (i32.add (local.get 0) (i32.add (ref.is_null (local.get 1)) (ref.is_null (local.get 2)))))))" };

/// Whether @p borrowed holds what $throws was given as @p argument.
void checkOops(PausedGuest& guest, BorrowedException const& borrowed, uint32_t argument)
{
    auto const exception = guest.exception(borrowed);
    REQUIRE(exception.has_value());
    REQUIRE(exception->payload.size() == 2);
    CHECK(exception->payload[0] == DebugValue { Value { I32 { argument } } });
    CHECK(boxed(guest, plain(exception->payload[1])) == argument);
}
} // namespace

TEST_CASE("DebugCalls.returnsAnUncaughtException")
{
    auto debugged = DebuggedGuest { eachDispatch(), { .throws = StopOnThrow::Yes } };
    auto const module = debugged.load("a", ThrowingGuest);
    auto const instance = debugged.instantiate(module);
    std::ignore = debugged.breakAt(module, 5, 0);
    auto evaluated = false;
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        if (std::exchange(evaluated, true))
            return Resume {};
        auto const thrown = uncaught(evaluate(guest, 0, 5));
        CHECK(thrown.tag == instance.tag("oops").value().address());
        REQUIRE(thrown.payload.size() == 2);
        CHECK(thrown.payload[0] == Value { I32 { 5 } });
        CHECK(boxed(guest, thrown.payload[1]) == 5);

        // One whose payload is an exception is shown to its end.
        auto const outer = uncaught(evaluate(guest, 1, 6));
        CHECK(outer.tag == instance.tag("outer").value().address());
        auto const inner = guest.borrow(std::get<Ref>(outer.payload.at(0)));
        REQUIRE(inner.has_value());
        CHECK(guest.exception(*inner).value().tag == thrown.tag);
        checkOops(guest, *inner, 6);
        return Resume {};
    };
    CHECK(debugged.call(instance, "main", 7) == 7U);
    CHECK(evaluated);
}

TEST_CASE("DebugCalls.anExceptionGivenIsGoodUntilTheNextCall")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    defineHost(debugged, "same", [](auto&) -> std::expected<void, runtime::Abrupt> { return {}; });
    auto const library = debugged.load("b", R"((module
        (import "host" "same" (func (param i32) (result i32)))))");
    auto const outcome = runMain(debugged, ThrowingGuest, 7, 1, [&](PausedGuest& guest) {
        auto const giveOne = [&](uint32_t argument) {
            return std::get<Ref>(evaluate(guest, 2, { Value { I32 { argument } } }).value());
        };
        auto const first = giveOne(8);
        auto const borrowed = guest.borrow(first);
        REQUIRE(borrowed.has_value());
        checkOops(guest, *borrowed, 8);

        // It cannot be passed back, and a refused call is one too.
        auto const refused = mismatchOf(evaluate(guest, 3, { Value { first } }));
        CHECK(refused == ValueMismatch { .kind = MismatchKind::ForeignReference, .index = 0 });
        CHECK(errorOf(guest.exception(*borrowed)) == DebugError::Expired);
        CHECK(errorOf(guest.borrow(first)) == DebugError::Expired);
        auto const null = Ref { runtime::nullReference({ .kind = binary::AbstractHeapType::Exn }) };
        CHECK(evaluate(guest, 3, { Value { null } }) == Value { I32 { 1 } });
        CHECK(errorOf(guest.borrow(null)) == DebugError::Expired);

        // A collection ends it, as does a call that enters no debug code.
        auto const second = giveOne(9);
        CHECK(guest.store().collect().has_value());
        CHECK(errorOf(guest.borrow(second)) == DebugError::Expired);
        auto const third = guest.borrow(giveOne(10));
        REQUIRE(third.has_value());
        std::ignore = debugged.instantiate(library);
        auto const same = guest.function(1, 0);
        REQUIRE(same.has_value());
        auto const args = std::array { Value { I32 { 3 } } };
        auto results = std::array<Value, 1> {};
        auto const fourth = guest.borrow(giveOne(11));
        REQUIRE(fourth.has_value());
        CHECK(guest.call(*same, args, results, Ample).has_value());
        CHECK(errorOf(guest.exception(*third)) == DebugError::Expired);
        CHECK(errorOf(guest.exception(*fourth)) == DebugError::Expired);
    });
    CHECK(outcome == 7U);
}

namespace
{
/// Function 0 never ends, function 1 gives back its argument, for a step of its own, and main loops as often
/// as its argument, stopping in the first turn.
constexpr auto LoopingGuest = std::string_view { R"((module (type $unary (func (param i32) (result i32)))
    (func (type $unary) (loop (br 0)) (unreachable))
    (func (type $unary) (local.get 0))
    (func (export "main") (type $unary) (local i32)
        nop
        (loop $again
            (local.set 1 (i32.add (local.get 1) (i32.const 1)))
            (br_if $again (i32.lt_u (local.get 1) (local.get 0))))
        (local.get 1))))" };
} // namespace

TEST_CASE("DebugCalls.chargesItsOwnBudget")
{
    auto const dispatch = eachDispatch();
    auto const undisturbed = [&] {
        auto debugged = DebuggedGuest { dispatch };
        CHECK(runMain(debugged, LoopingGuest, 50, 1, [](PausedGuest&) {}) == 50U);
        return debugged.store().used(Limit::Steps);
    }();
    // The guest has not one step to spare.
    auto debugged = DebuggedGuest { dispatch, {}, StoreLimits { .maxSteps = undisturbed } };
    auto const outcome = runMain(debugged, LoopingGuest, 50, 1, [&](PausedGuest& guest) {
        auto const before = guest.store().used(Limit::Steps);
        CHECK(before < undisturbed);
        for (auto const steps:
             { uint64_t { 0 }, uint64_t { 1000 }, std::numeric_limits<uint64_t>::max(), uint64_t { 10 } })
        {
            CHECK(trapOf(evaluate(guest, 0, 0, { .steps = steps })) == TrapCode::StepLimitExceeded);
            CHECK(guest.store().used(Limit::Steps) == before);
        }
        // Entering a function takes one.
        CHECK(trapOf(evaluate(guest, 1, 4, { .steps = 0 })) == TrapCode::StepLimitExceeded);
        CHECK(evaluate(guest, 1, 4, { .steps = 1 }) == 4U);
        CHECK(guest.store().used(Limit::Steps) == before);
    });
    CHECK(outcome == 50U);
    CHECK(debugged.store().used(Limit::Steps) == undisturbed);
}

TEST_CASE("DebugCalls.theBudgetCoversWhatAHostFunctionCalls")
{
    // The host function calls function 1, which never ends.
    auto debugged = DebuggedGuest { eachDispatch() };
    debugged.defineHost({ 1 });
    auto const outcome =
        runMain(debugged,
                R"((module (type $unary (func (param i32) (result i32)))
                    (import "host" "call" (func (type $unary)))
                    (func (type $unary) (loop (br 0)) (unreachable))
                    (func (type $unary) (call 0 (local.get 0)))
                    (func (export "main") (type $unary) nop (local.get 0))))",
                3,
                1,
                [](PausedGuest& guest) {
                    auto const before = guest.store().used(Limit::Steps);
                    CHECK(trapOf(evaluate(guest, 2, 0, { .steps = 100 })) == TrapCode::StepLimitExceeded);
                    CHECK(guest.store().used(Limit::Steps) == before);
                });
    CHECK(outcome == 3U);
}

TEST_CASE("DebugCalls.sharesTheDepthLimit")
{
    // Function 0 is as many frames deep as its argument says, and one more.
    auto debugged = DebuggedGuest { eachDispatch(), {}, StoreLimits { .maxCallDepth = 10 } };
    auto const outcome = runMain(debugged,
                                 R"((module (type $unary (func (param i32) (result i32)))
                    (func $deep (type $unary)
                        (if (result i32) (local.get 0)
                            (then (i32.add (i32.const 1)
                                (call $deep (i32.sub (local.get 0) (i32.const 1)))))
                            (else (i32.const 0))))
                    (func $stops (type $unary) nop (call $deep (local.get 0)))
                    (func (export "main") (type $unary) (call $stops (local.get 0)))))",
                                 7,
                                 1,
                                 [](PausedGuest& guest) {
                                     // Two of the ten are the paused guest's.
                                     CHECK(evaluate(guest, 0, 7) == 7U);
                                     CHECK(trapOf(evaluate(guest, 0, 8)) == TrapCode::CallStackExhausted);
                                     CHECK(evaluate(guest, 0, 7) == 7U);
                                 });
    CHECK(outcome == 7U);
}

TEST_CASE("DebugCalls.aCallThatGrowsMemoryIsSeenByTheGuest")
{
    // The guest loads from the page the call added, and from the first, which moved.
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const outcome = runMain(debugged,
                                 R"((module (type $unary (func (param i32) (result i32)))
                    (memory 1) (data (i32.const 0) "\02")
                    (func (type $unary)
                        (drop (memory.grow (i32.const 1)))
                        (i32.store (i32.const 65536) (local.get 0))
                        (memory.size))
                    (func (export "main") (type $unary)
                        nop (i32.add (i32.load (local.get 0)) (i32.load (i32.const 0))))))",
                                 65'536,
                                 1,
                                 [](PausedGuest& guest) {
                                     CHECK(guest.memorySize(0, 0) == 65'536);
                                     CHECK(evaluate(guest, 0, 40) == 2U);
                                     CHECK(guest.memorySize(0, 0) == 2 * 65'536);
                                 });
    CHECK(outcome == 42U);
}

namespace
{
/// Function 0 allocates as many boxes as its argument, all garbage. Function 1 adds to a box. Main keeps a
/// box in a local, one as an operand and one in an exception's payload, past garbage, and adds them up.
constexpr auto KeepingGuest = std::string_view { R"((module (type $box (struct (field (mut i32))))
    (type $unary (func (param i32) (result i32)))
    (tag $oops (param (ref $box)))
    (func $churn (type $unary)
        (loop $again
            (drop (struct.new $box (local.get 0)))
            (br_if $again (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
        (local.get 0))
    (func (param (ref null $box) i32) (result i32)
        (struct.set $box 0 (local.get 0)
            (i32.add (struct.get $box 0 (local.get 0)) (local.get 1)))
        (struct.get $box 0 (local.get 0)))
    (func (export "main") (type $unary) (local $kept (ref null $box)) (local $exn exnref)
        (drop (struct.new $box (i32.const 0)))
        (local.set $kept (struct.new $box (local.get 0)))
        (local.set $exn (block $caught (result exnref)
            (try_table (catch_all_ref $caught) (throw $oops (struct.new $box (i32.const 100))))
            (unreachable)))
        (struct.new $box (i32.const 1000))
        nop
        (struct.get $box 0)
        (i32.add (struct.get $box 0 (local.get $kept)))
        (i32.add (struct.get $box 0 (block $caught (result (ref $box))
            (try_table (catch $oops $caught) (throw_ref (local.get $exn)))
            (unreachable)))))))" };
} // namespace

TEST_CASE("DebugCalls.aCallThatCollectsKeepsTheGuestsObjects")
{
    // At the nop, and before throw_ref, whose exception is an operand then.
    auto const options = GENERATE(DebuggerOptions {}, DebuggerOptions { .throws = StopOnThrow::Yes });
    auto const dispatch = eachDispatch();
    auto const stops = std::size_t { options.throws == StopOnThrow::Yes ? 3U : 1U };
    auto undisturbed = std::vector<std::string> {};
    {
        auto alone = DebuggedGuest { dispatch, options };
        auto const outcome = runMain(alone, KeepingGuest, 1, stops, [&](PausedGuest& guest) {
            undisturbed.push_back(framesOf(alone, guest));
        });
        CHECK(outcome == 1101U);
    }
    auto debugged = DebuggedGuest { dispatch, options, StoreLimits { .maxGcHeapBytes = 4096 } };
    auto const& store = runtimeOf(debugged.store());
    auto stop = std::size_t { 0 };
    auto adds = uint32_t { 0 };
    auto const outcome = runMain(debugged, KeepingGuest, 1, stops, [&](PausedGuest& guest) {
        auto const locals = guest.locals(0).value();
        auto const kept = plain(locals.at(1));
        auto const collections = store.completedCollections();
        CHECK(evaluate(guest, 0, 1000) == 0U);
        CHECK(store.completedCollections() > collections);

        // Positions and handles are good; an exception is read again.
        CHECK(framesOf(debugged, guest) == undisturbed.at(stop++));
        if (guest.reason() == StopReason::Throw)
        {
            auto const thrown = guest.thrownPayload().value();
            CHECK(boxed(guest, plain(thrown.at(0))) == 100);
            return;
        }
        CHECK(boxed(guest, plain(guest.operands(0).value().at(0))) == 1000);
        CHECK(boxed(guest, kept) == 1);
        CHECK(plain(guest.locals(0).value().at(1)) != Value {});
        CHECK(errorOf(guest.exception(std::get<BorrowedException>(locals.at(2)))) == DebugError::Expired);
        auto const again = std::get<BorrowedException>(guest.locals(0).value().at(2));
        CHECK(boxed(guest, plain(guest.exception(again).value().payload.at(0))) == 100);

        // An object goes into a call as its handle, and what the call changes is the guest's.
        CHECK(evaluate(guest, 1, { kept, Value { I32 { 9 } } }) == Value { I32 { 10 } });
        CHECK(boxed(guest, kept) == 10);
        ++adds;
        auto released = Value {};
        {
            auto const scope = RootScope { guest.store() };
            released = plain(guest.locals(0).value().at(1));
        }
        CHECK(mismatchOf(evaluate(guest, 1, { released, Value { I32 { 9 } } })).kind
              == MismatchKind::ForeignReference);
    });
    CHECK(adds == 1);
    CHECK(outcome == 1110U);
}

TEST_CASE("DebugCalls.anInterruptEndsBoth")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    defineHost(debugged,
               "interrupt",
               [&store = runtimeOf(debugged.store())](auto&) -> std::expected<void, runtime::Abrupt> {
                   store.interrupter()->interrupt();
                   return {};
               });
    auto const outcome =
        runMain(debugged,
                R"((module (type $unary (func (param i32) (result i32)))
                    (import "host" "interrupt" (func $interrupt (type $unary)))
                    (func (type $unary) (loop (drop (call $interrupt (i32.const 0))) (br 0)) (unreachable))
                    (func $same (type $unary) (local.get 0))
                    (func (export "main") (type $unary) nop (call $same (local.get 0)))))",
                1,
                1,
                [](PausedGuest& guest) {
                    CHECK(evaluate(guest, 2, 5) == 5U);
                    CHECK(isInterrupted(evaluate(guest, 1, 0)));
                    CHECK(isInterrupted(evaluate(guest, 2, 5)));
                    // The guest is still to be read.
                    CHECK(guest.locals(0).value() == std::vector<DebugValue> { Value { I32 { 1 } } });
                });
    CHECK(isInterrupted(outcome));
}

TEST_CASE("DebugCalls.anInterruptedCollectionLeavesTheHeapWhole")
{
    // The call ends with a collection paused half way, which whatever comes next completes.
    auto debugged = DebuggedGuest { eachDispatch() };
    auto& store = runtimeOf(debugged.store());
    defineHost(debugged, "pause", [&store](auto&) -> std::expected<void, runtime::Abrupt> {
        store.interrupter()->interrupt();
        CHECK_FALSE(store.collect(isoline::garbagecollection::CollectionCause::HostRequest).has_value());
        return {};
    });
    static_assert(isoline::garbagecollection::CollectionPollItems < 5'000);
    auto const outcome =
        runMain(debugged,
                R"((module (type $box (struct (field i32))) (type $unary (func (param i32) (result i32)))
                    (import "host" "pause" (func $pause (type $unary)))
                    (table 20000 (ref null $box) (struct.new $box (i32.const 9)))
                    (func (export "main") (type $unary) (local $kept (ref null $box))
                        (drop (struct.new $box (i32.const 0)))
                        (local.set $kept (struct.new $box (local.get 0)))
                        nop
                        (struct.get $box 0 (local.get $kept)))))",
                6,
                1,
                [&](PausedGuest& guest) {
                    auto const kept = plain(guest.locals(0).value().at(1));
                    CHECK(isInterrupted(evaluate(guest, 0, 0)));
                    CHECK(store.isCollectionPaused());
                    CHECK(boxed(guest, kept) == 6);
                    CHECK(boxed(guest, plain(guest.locals(0).value().at(1))) == 6);
                    CHECK_FALSE(store.isCollectionPaused());
                });
    // The guest polls nowhere after the stop.
    CHECK(outcome == 6U);
}

TEST_CASE("DebugCalls.callsAtATrap")
{
    // Function 1 gives back its argument.
    struct Case
    {
        std::string_view main;             ///< Main's body, which traps.
        StoreLimits limits;                ///< Under these.
        TrapCode trap;                     ///< So.
        std::optional<TrapCode> evaluated; ///< How a call at the trap ends, where it does not return.
    };
    auto const cases = std::vector<Case> {
        { .main = "unreachable", .limits = {}, .trap = TrapCode::Unreachable, .evaluated = {} },
        // No frame is left.
        { .main = "(return_call $trap (local.get 0))",
          .limits = {},
          .trap = TrapCode::HostTrap,
          .evaluated = {} },
        // The guest's steps are used up, the call's are not.
        { .main = "(loop (br 0)) unreachable",
          .limits = { .maxSteps = 100 },
          .trap = TrapCode::StepLimitExceeded,
          .evaluated = {} },
        // The stack they share is.
        { .main = "(call $main (local.get 0))",
          .limits = { .maxCallDepth = 20 },
          .trap = TrapCode::CallStackExhausted,
          .evaluated = TrapCode::CallStackExhausted },
    };
    auto const& row = cases[GENERATE_REF(range(std::size_t { 0 }, cases.size()))];
    CAPTURE(row.main);
    auto const wat = std::string { R"((module (type $unary (func (param i32) (result i32)))
        (import "host" "trap" (func $trap (type $unary)))
        (func (type $unary) (local.get 0))
        (func $main (export "main") (type $unary) )" }
                     + std::string { row.main } + "))";
    auto const dispatch = eachDispatch();
    auto const run = [&](std::function<void(DebuggedGuest&, PausedGuest&)> const& handle) {
        auto debugged = DebuggedGuest { dispatch, { .traps = StopOnTrap::Yes }, row.limits };
        defineHost(debugged, "trap", [](auto&) -> std::expected<void, runtime::Abrupt> {
            return std::unexpected { runtime::Abrupt { Trap { TrapCode::HostTrap } } };
        });
        auto const at = [&](PausedGuest& guest) {
            handle(debugged, guest);
        };
        CHECK(trapOf(runMain(debugged, wat, 3, 1, at)) == row.trap);
        auto const steps = debugged.store().used(Limit::Steps);
        // The store is as good as ever.
        CHECK(trapOf(runMain(debugged, wat, 3, 1, at)) == row.trap);
        return steps;
    };
    auto undisturbed = std::string {};
    auto const expected =
        run([&](DebuggedGuest& debugged, PausedGuest& guest) { undisturbed = framesOf(debugged, guest); });
    auto const steps = run([&](DebuggedGuest& debugged, PausedGuest& guest) {
        CHECK(guest.trap()->code == row.trap);
        for (auto const argument: { 4U, 5U })
        {
            auto const evaluated = evaluate(guest, 1, argument, { .steps = 50 });
            CHECK(trapOf(evaluated) == row.evaluated);
            if (!row.evaluated)
                CHECK(evaluated == argument);
        }
        CHECK(framesOf(debugged, guest) == undisturbed);
        CHECK(guest.trap()->code == row.trap);
    });
    CHECK(steps == expected);
}

TEST_CASE("DebugCalls.aCallThatCollectsAtATrapKeepsTheLocals")
{
    auto debugged = DebuggedGuest { eachDispatch(),
                                    { .traps = StopOnTrap::Yes },
                                    StoreLimits { .maxGcHeapBytes = 4096 } };
    auto const& store = runtimeOf(debugged.store());
    auto const outcome =
        runMain(debugged,
                R"((module (type $box (struct (field i32))) (type $unary (func (param i32) (result i32)))
                    (func $churn (type $unary)
                        (loop $again
                            (drop (struct.new $box (local.get 0)))
                            (br_if $again (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
                        (local.get 0))
                    (func $traps (type $unary) (local $kept (ref null $box))
                        (drop (struct.new $box (i32.const 0)))
                        (local.set $kept (struct.new $box (i32.add (local.get 0) (i32.const 1))))
                        (i32.div_u (local.get 0) (i32.const 0)))
                    (func (export "main") (type $unary) (local $kept (ref null $box))
                        (local.set $kept (struct.new $box (local.get 0)))
                        (struct.new $box (i32.const 9))
                        (drop (call $traps (local.get 0)))
                        (struct.get $box 0))))",
                5,
                1,
                [&](PausedGuest& guest) {
                    auto const collections = store.completedCollections();
                    CHECK(evaluate(guest, 0, 1000) == 0U);
                    CHECK(store.completedCollections() > collections);
                    CHECK(framesOf(debugged, guest) == "a1:10 a2:6");
                    CHECK(boxed(guest, plain(guest.locals(0).value().at(1))) == 6);
                    CHECK(boxed(guest, plain(guest.locals(1).value().at(1))) == 5);
                    CHECK(boxed(guest, plain(guest.operands(1).value().at(0))) == 9);
                });
    CHECK(trapOf(outcome) == TrapCode::IntegerDivideByZero);
}

TEST_CASE("DebugCalls.aTrapPassedOnIsReportedOnceThoughTheClientEvaluates")
{
    // The host function calls $traps, then $cleansUp, which stops at a breakpoint, and passes the trap on.
    // Function 1 traps for 0; the client evaluates it, and through a host function too, at each stop.
    auto debugged = DebuggedGuest { eachDispatch(), { .traps = StopOnTrap::Yes } };
    debugged.imports.define(
        "host",
        "call",
        binary::FuncType { .params = { binary::I32 }, .results = { binary::I32 } },
        runtime::makeHostFunction(
            [](runtime::HostContext& context,
               std::span<runtime::Value const> args,
               std::span<runtime::Value> results) noexcept -> std::expected<void, runtime::Abrupt> {
                // The client calls it too, with no calling instance.
                auto const& functions = context.store().moduleInstance(0).functions;
                auto trapped = context.invoke(functions.at(1), args, results);
                CHECK(context.invoke(functions.at(2), args, results).has_value());
                return trapped;
            }));
    auto const module = debugged.load("a", R"((module (type $unary (func (param i32) (result i32)))
        (import "host" "call" (func $host (type $unary)))
        (func $traps (type $unary) (i32.div_u (i32.const 6) (local.get 0)))
        (func $cleansUp (type $unary) nop (local.get 0))
        (func (export "main") (type $unary) (call $host (local.get 0)))))");
    auto const instance = debugged.instantiate(module);
    breakAtNops(debugged, module);
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        CHECK(trapOf(evaluate(guest, 1, 0)) == TrapCode::IntegerDivideByZero);
        CHECK(trapOf(evaluate(guest, 0, 0)) == TrapCode::IntegerDivideByZero);
        CHECK(evaluate(guest, 0, 2) == 2U);
        return std::nullopt;
    };
    CHECK(trapOf(debugged.call(instance, "main", 0)) == TrapCode::IntegerDivideByZero);
    CHECK(debugged.stops == std::vector<std::string> { "Trap a0:2 host a2:1", "Breakpoint a1:0 host a2:1" });
}

TEST_CASE("DebugCalls.manyCallsLeaveNothing")
{
    // Main itself needs the three exceptions there is room for: two it holds, and one as it is thrown.
    auto debugged = DebuggedGuest {
        eachDispatch(), {}, StoreLimits { .maxExceptions = 3, .maxGcHeapBytes = 4096, .maxHostRoots = 4 }
    };
    auto const outcome = runMain(debugged, ThrowingGuest, 7, 1, [](PausedGuest& guest) {
        auto const& store = runtimeOf(guest.store());
        auto const roots = store.hostRoots().used();
        auto const steps = guest.store().used(Limit::Steps);
        auto wrong = std::size_t { 0 };
        for (auto const round: std::views::iota(uint32_t { 0 }, uint32_t { 2000 }))
        {
            auto const scope = RootScope { guest.store() };
            auto const args = std::vector { Value { I32 { round } } };
            // An exception thrown, one within another, one returned, an object, a trap, and a refusal.
            auto const thrown = evaluate(guest, 0, args);
            auto const wrapped = evaluate(guest, 1, args);
            auto const given = evaluate(guest, 2, args);
            auto const box = evaluate(guest, 4, args);
            auto const isRight =
                !thrown && thrown.error().failure() == CallFailure::UncaughtException && !wrapped
                && wrapped.error().failure() == CallFailure::UncaughtException && given && box
                && guest.store().structGet(std::get<Ref>(*box), 0)
                && trapOf(evaluate(guest, 0, args, { .steps = 0 })) == TrapCode::StepLimitExceeded
                && !evaluate(guest, 0, { Value { I64 { 0 } } });
            wrong += isRight ? 0 : 1;
        }
        CHECK(wrong == 0);
        CHECK(store.hostRoots().used() == roots);
        CHECK(guest.store().used(Limit::Steps) == steps);
        CHECK(store.invocationDepth() == 1);
        CHECK(guest.frames().size() == 1);
    });
    CHECK(outcome == 7U);
    CHECK(runtimeOf(debugged.store()).hostRoots().used() == 0);
}
