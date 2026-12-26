// SPDX-License-Identifier: Apache-2.0
//
// Invocations interleaved across stacks on every engine (P12 D6, D18): a guest suspended on a fiber while the
// thread, or another fiber, calls into the same store. The call depth and the stack values count every
// stack's frames, suspended ones included; the nesting is each stack's own; the steps are the running host
// entry's.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cfenv>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Inline.hpp>
#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Extern.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/Contract.hpp>
#include <isoline/api/testing/EngineRows.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/api/testing/SettledStack.hpp>
#include <isoline/execution/TypedLane.hpp>
#include <isoline/fiber/Fiber.hpp>
#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberBackendChoice.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/testing/ComponentOrigin.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/runtime/testing/FiberDriver.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::api::CallError;
using isoline::api::Engine;
using isoline::api::ExecutionEngine;
using isoline::api::ExecutionMode;
using isoline::api::Function;
using isoline::api::FuncType;
using isoline::api::HostContext;
using isoline::api::I32;
using isoline::api::Imports;
using isoline::api::Instance;
using isoline::api::Limit;
using isoline::api::Store;
using isoline::api::StoreLimits;
using isoline::api::Trap;
using isoline::api::TrapCode;
using isoline::api::Value;
using isoline::api::testing::BuildRunsGuardPages;
using isoline::api::testing::EngineRow;
using isoline::api::testing::engineRows;
using isoline::api::testing::engineRowsWithGuardPages;
using isoline::api::testing::onSettledStack;
using isoline::api::testing::runtimeOf;
using isoline::api::testing::contract::onPreparedThread;
using isoline::api::testing::contract::TypeI32;
using isoline::fiber::FiberState;
using isoline::runtime::testing::FiberDriver;

namespace
{

/// What a host function ends with.
using Outcome = std::expected<void, isoline::api::Abrupt>;

/// The least native stack grant of the cases' Deterministic compiled engine: four times the small fiber's.
constexpr auto DeterministicGrant = uint64_t { 1024 } * 1024;

/// dive(n) and probe(n) take n + 1 frames and return n; dive's innermost calls yield, dive-then-trap's then
/// traps, dive-then-load's then loads past its memory; nest(n) re-enters through reenter while n > 0, then
/// yields; kick
/// calls yield once; third(n) yields, then returns the bits of the f32 1 / n; ratio(n) returns them at once.
constexpr auto Guest = std::string_view { R"((module
    (import "host" "yield" (func $yield))
    (import "host" "reenter" (func $reenter (param i32)))
    (memory 1)
    (func $dive (export "dive") (param i32) (result i32)
        (if (result i32) (i32.eqz (local.get 0))
            (then (call $yield) (i32.const 0))
            (else (i32.add (call $dive (i32.sub (local.get 0) (i32.const 1))) (i32.const 1)))))
    (func $probe (export "probe") (param i32) (result i32)
        (if (result i32) (i32.eqz (local.get 0))
            (then (i32.const 0))
            (else (i32.add (call $probe (i32.sub (local.get 0) (i32.const 1))) (i32.const 1)))))
    (func $diveThenTrap (export "dive-then-trap") (param i32) (result i32)
        (if (result i32) (i32.eqz (local.get 0))
            (then (call $yield) (unreachable))
            (else (i32.add (call $diveThenTrap (i32.sub (local.get 0) (i32.const 1))) (i32.const 1)))))
    (func $diveThenLoad (export "dive-then-load") (param i32) (result i32)
        (if (result i32) (i32.eqz (local.get 0))
            (then (call $yield) (i32.load (i32.const 65536)))
            (else (i32.add (call $diveThenLoad (i32.sub (local.get 0) (i32.const 1))) (i32.const 1)))))
    (func (export "third") (param i32) (result i32)
        (call $yield)
        (i32.reinterpret_f32 (f32.div (f32.const 1) (f32.convert_i32_s (local.get 0)))))
    (func (export "ratio") (param i32) (result i32)
        (i32.reinterpret_f32 (f32.div (f32.const 1) (f32.convert_i32_s (local.get 0)))))
    (func (export "nest") (param i32)
        (if (local.get 0)
            (then (call $reenter (i32.sub (local.get 0) (i32.const 1))))
            (else (call $yield))))
    (func (export "kick") (call $yield)))
)" };

/// The exports Guest's cases call.
constexpr auto GuestExports = std::to_array<std::string_view>(
    { "dive", "probe", "dive-then-trap", "dive-then-load", "nest", "kick", "third", "ratio" });

/// hold(n) makes an exception of payload n, holds its exnref in a local across a yield, then rethrows it and
/// returns the payload it catches; churn(n) makes one and drops it, returning n.
constexpr auto ExceptionGuest = std::string_view { R"((module
    (import "host" "yield" (func $yield))
    (import "host" "reenter" (func $reenter (param i32)))
    (tag $t (param i32))
    (func $make (param i32) (result exnref)
        (block $caught (result exnref)
            (try_table (catch_all_ref $caught) (throw $t (local.get 0)))
            (unreachable)))
    (func (export "hold") (param i32) (result i32)
        (local $held exnref)
        (local.set $held (call $make (local.get 0)))
        (call $yield)
        (block $payload (result i32)
            (try_table (catch $t $payload) (throw_ref (local.get $held)))
            (unreachable)))
    (func (export "churn") (param i32) (result i32)
        (drop (call $make (local.get 0)))
        (local.get 0)))
)" };

/// The exports ExceptionGuest's case calls.
constexpr auto ExceptionGuestExports = std::to_array<std::string_view>({ "hold", "churn" });

/// A guest every engine compiles, exception handling aside, whose host alloc makes two exceptions of the
/// store's tag and drops them: in an arena of one, the second sweeps the first away. kick yields;
/// alloc-after-yield(n) yields, then allocs, and returns n; nest(n) re-enters through reenter while n > 0,
/// then allocs.
constexpr auto AllocGuest = std::string_view { R"((module
    (import "host" "yield" (func $yield))
    (import "host" "reenter" (func $reenter (param i32)))
    (import "host" "alloc" (func $alloc))
    (func (export "kick") (call $yield))
    (func (export "alloc-after-yield") (param i32) (result i32)
        (call $yield)
        (call $alloc)
        (local.get 0))
    (func (export "nest") (param i32)
        (if (local.get 0)
            (then (call $reenter (i32.sub (local.get 0) (i32.const 1))))
            (else (call $alloc)))))
)" };

/// The exports AllocGuest's cases call.
constexpr auto AllocGuestExports = std::to_array<std::string_view>({ "kick", "alloc-after-yield", "nest" });

/// The guest an Interleaving runs, and who its host functions are defined by.
struct GuestSpec
{
    std::string_view text = Guest;                            ///< The module, in the text format.
    std::span<std::string_view const> exports = GuestExports; ///< The exports the case calls.
    /// Who defines yield, reenter and alloc: the component runtime's own do not hold an exception sweep off
    /// (P12 item 21).
    isoline::runtime::HostOrigin hostOrigin = isoline::runtime::HostOrigin::Embedder;
};

/// A host function of @p origin of @p function: the component runtime's own through its passkey.
template <typename F>
[[nodiscard]] std::shared_ptr<isoline::api::IHostFunction> hostFunctionOf(F function,
                                                                          isoline::runtime::HostOrigin origin)
{
    if (origin == isoline::runtime::HostOrigin::Component)
        return isoline::api::makeHostFunction(std::move(function),
                                              isoline::runtime::testing::ComponentOriginAccess::key());
    return isoline::api::makeHostFunction(std::move(function));
}

/// One call's outcome: its single i32 result, or how it failed.
using Result = std::expected<uint32_t, CallError>;

/// The trap @p result ended with; nullopt for a result or another failure.
[[nodiscard]] std::optional<TrapCode> trapOf(Result const& result)
{
    if (result.has_value())
        return std::nullopt;
    auto const* trap = std::get_if<Trap>(&result.error().detail);
    if (trap == nullptr)
        return std::nullopt;
    return trap->code;
}

/// A store under the cases' limits running Guest on one engine row, with up to two fiber drivers. A host
/// yield suspends the driver whose fiber the store runs on, and otherwise runs the case's hook.
class Interleaving
{
  public:
    explicit Interleaving(EngineRow const& row,
                          StoreLimits limits = StoreLimits { .maxCallDepth = 64, .maxNestedInvocations = 3 },
                          ExecutionMode mode = ExecutionMode::Production,
                          GuestSpec const& guest = GuestSpec {}):
        _engine { configOf(limits, row, mode) },
        _allocator { _engine.defaultMemoryAllocator() },
        _store { _engine, *_allocator },
        _first { runtimeOf(_store), _stacks },
        _second { runtimeOf(_store), _stacks },
        _tag { runtimeOf(_store).addTag(runtimeOf(_store).internType(isoline::binary::FuncType {})).value() }
    {
        auto const bytes = isoline::text::compileText(guest.text, isoline::text::TextLimits {});
        REQUIRE(bytes.has_value());
        auto module = _engine.load(*bytes);
        REQUIRE(module.has_value());
        auto imports = Imports {};
        imports.define(
            "host",
            "yield",
            FuncType {},
            hostFunctionOf(
                [this](HostContext&, std::span<Value const>, std::span<Value>) noexcept -> Outcome {
                    for (auto* driver: { &_first, &_second, third })
                        if (driver != nullptr && driver->runsTheStore())
                        {
                            if (suspending)
                                suspending();
                            driver->suspend();
                            if (resumed)
                                resumed();
                            return Outcome {};
                        }
                    if (hook)
                        hook();
                    return Outcome {};
                },
                guest.hostOrigin));
        imports.define(
            "host",
            "reenter",
            FuncType { .params = { TypeI32 }, .results = {} },
            hostFunctionOf(
                [this](HostContext&, std::span<Value const> args, std::span<Value>) noexcept -> Outcome {
                    auto const nested = call("nest", std::get<I32>(args[0]).bits, 0);
                    if (auto const trap = trapOf(nested))
                        return std::unexpected { isoline::api::Abrupt { Trap { *trap } } };
                    return Outcome {};
                },
                guest.hostOrigin));
        imports.define(
            "host",
            "alloc",
            FuncType {},
            hostFunctionOf(
                [this](HostContext& context, std::span<Value const>, std::span<Value>) noexcept -> Outcome {
                    for ([[maybe_unused]] auto const made: std::views::iota(0, 2))
                        if (auto const exception = context.addException(_tag, {}); !exception)
                            return std::unexpected { exception.error() };
                    return Outcome {};
                },
                guest.hostOrigin));
        auto instance = _store.instantiate(*module, imports);
        if (!instance)
            FAIL("instantiation failed with alternative " << instance.error().index());
        _instance.emplace(std::move(*instance));
        for (auto const name: guest.exports)
        {
            auto function = _instance->function(name);
            REQUIRE(function.has_value());
            _exports.emplace(name, std::move(*function));
        }
    }

    /// Calls @p name with @p argument, if any, expecting @p results results. It asserts nothing: it runs on
    /// fibers and in host functions, where a failed assertion's exception would end the process.
    [[nodiscard]] Result call(std::string_view name,
                              std::optional<uint32_t> argument,
                              std::size_t results = 1)
    {
        auto const& function = _exports.at(name);
        auto const one = std::array<Value, 1> { I32 { argument.value_or(0) } };
        auto const args = std::span { one }.first(argument ? 1 : 0);
        auto out = std::vector<Value>(results);
        auto const called = _store.call(function, args, out);
        if (!called)
            return std::unexpected { called.error() };
        if (results == 0)
            return 0U;
        return std::get<I32>(out[0]).bits;
    }

    /// call() of a (i32) -> i32 export through a typed call, as TypedCall::call() is to be inlined.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE Result callTyped(std::string_view name, uint32_t argument)
    {
        return _typed.at(name).call(_store, argument);
    }

    /// Whether the next typed call from here takes the fast lane: never on an engine without one.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE bool isLaneOpen()
    {
        auto const* target =
            isoline::api::testing::RuntimeAccess::typedTargetOf(_store, _exports.at("probe"));
        return target != nullptr && target->lane->admits(isoline::execution::stackPointerNow());
    }

    /// Makes the typed calls of @p names, (i32) -> i32 exports.
    void makeTyped(std::span<std::string_view const> names)
    {
        for (auto const name: names)
        {
            auto typed = _store.typed<uint32_t(uint32_t)>(_exports.at(name));
            REQUIRE(typed.has_value());
            _typed.emplace(name, *typed);
        }
    }

    [[nodiscard]] Engine const& engine() const noexcept { return _engine; }
    [[nodiscard]] Store& store() noexcept { return _store; }
    [[nodiscard]] FiberDriver& first() noexcept { return _first; }
    [[nodiscard]] FiberDriver& second() noexcept { return _second; }
    [[nodiscard]] isoline::fiber::testing::SystemFiberStacks& stacks() noexcept { return _stacks; }

    /// A driver of the case's own, whose fiber a yield suspends as the other two's; null for none.
    FiberDriver* third = nullptr;

    /// What a yield off every driver's fiber runs.
    std::function<void()> hook;

    /// What a yield off a driver's fiber runs on the fiber just before it suspends it.
    std::function<void()> suspending;

    /// What a yield that suspended a driver's fiber runs once that fiber is resumed, on the resuming thread.
    std::function<void()> resumed;

  private:
    /// The engine configuration of @p row under @p limits, in @p mode.
    [[nodiscard]] static isoline::api::EngineConfig configOf(StoreLimits const& limits,
                                                             EngineRow const& row,
                                                             ExecutionMode mode)
    {
        auto config = isoline::api::testing::contract::configOf(limits, row);
        config.mode = mode;
        // A Deterministic compiled engine is admitted only with a grant covering its own store limits; at
        // least DeterministicGrant, so that the cases' 256 KiB fiber cannot hold it.
        if (auto const rule = isoline::api::hostFrameRule();
            rule && mode == ExecutionMode::Deterministic && row.engine == ExecutionEngine::Compiled)
            config.nativeStackBytes = std::max(
                DeterministicGrant,
                isoline::api::requiredNativeStack(*rule, config.store, isoline::api::WideValues::No));
        return config;
    }

    Engine _engine;
    std::unique_ptr<isoline::api::IMemoryAllocator>
        _allocator; ///< The heap's, or reserved memories in guard mode.
    Store _store;
    isoline::fiber::testing::SystemFiberStacks _stacks;
    FiberDriver _first;
    FiberDriver _second;
    isoline::runtime::TagAddr _tag; ///< A tag of no params, which alloc makes its exceptions of.
    std::optional<Instance> _instance;
    std::map<std::string_view, Function> _exports; ///< Guest's exports, looked up once, on the thread.
    std::map<std::string_view, isoline::api::TypedCall<uint32_t(uint32_t)>> _typed; ///< makeTyped()'s.
};

} // namespace

TEST_CASE("ExecutionContext.suspendedFramesCountTowardsTheCallDepth")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    auto cases = Interleaving { row };
    auto const held = cases.store().openInvocation(); // The outermost host entry's budget.
    auto result = Result {};
    REQUIRE(cases.first().start([&] { result = cases.call("dive", 10); }) == FiberState::Suspended);
    CHECK(cases.call("probe", 52) == Result { 52U }); // 11 + 53 = 64.
    CHECK(trapOf(cases.call("probe", 53)) == TrapCode::CallStackExhausted);
    CHECK(cases.first().resume() == FiberState::Finished);
    CHECK(result == Result { 10U });
    CHECK(cases.call("probe", 63) == Result { 63U });
    CHECK(runtimeOf(cases.store()).chargedStackValues() == 0);
}

namespace
{

/// The exports the typed cases call.
constexpr auto TypedExports = std::to_array<std::string_view>({ "dive", "probe", "dive-then-trap" });

/// Calls a typed probe, which readies the lane, and requires it open on the compiled engine.
ISOLINE_ALWAYS_INLINE inline void openLane(Interleaving& cases, EngineRow const& row)
{
    REQUIRE(cases.callTyped("probe", 1) == Result { 1U });
    REQUIRE(cases.isLaneOpen() == (row.engine == ExecutionEngine::Compiled));
}

} // namespace

TEST_CASE("ExecutionContext.aTypedCallRunsAFiberUnderIt")
{
    // A typed call in the lane, whose host function starts a fiber that makes a typed call of its own,
    // suspends in the guest, and is resumed to its end while the first call is in progress. Every stack's
    // frames count, the lane is shut on both stacks until the first call ends, however either ends, and is
    // open after it. (A guest suspended past the end of the call: aFiberOutlivesTheTypedCallItStartedUnder.)
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    auto const outer = GENERATE(std::string_view { "dive" }, std::string_view { "dive-then-trap" });
    auto const inner = GENERATE(std::string_view { "dive" }, std::string_view { "dive-then-trap" });
    CAPTURE(row.name, outer, inner);
    onSettledStack([&] {
        auto cases = Interleaving { row };
        cases.makeTyped(TypedExports);
        openLane(cases, row);
        for ([[maybe_unused]] auto const round: std::views::iota(0, 2))
        {
            auto fiberResult = Result {};
            auto states = std::vector<FiberState> {};
            auto nested = std::vector<Result> {};
            auto isOpen = std::vector<bool> {};
            auto charged = std::vector<uint64_t> {};
            auto fiber =
                std::optional<FiberDriver> { std::in_place, runtimeOf(cases.store()), cases.stacks() };
            cases.third = &*fiber;
            cases.hook = [&] {
                charged.push_back(runtimeOf(cases.store()).chargedStackValues());
                isOpen.push_back(cases.isLaneOpen());
                states.push_back(fiber->start([&] {
                    isOpen.push_back(cases.isLaneOpen());
                    fiberResult = cases.callTyped(inner, 10);
                }));
                isOpen.push_back(cases.isLaneOpen());
                nested.push_back(cases.callTyped("probe", 46)); // 6 + 11 + 47 = 64.
                nested.push_back(cases.callTyped("probe", 47));
                states.push_back(fiber->resume());
                charged.push_back(runtimeOf(cases.store()).chargedStackValues());
            };
            auto const result = cases.callTyped(outer, 5);
            cases.hook = nullptr;
            cases.third = nullptr;
            if (outer == "dive")
                CHECK(result == Result { 5U });
            else
                CHECK(trapOf(result) == TrapCode::Unreachable);
            if (inner == "dive")
                CHECK(fiberResult == Result { 10U });
            else
                CHECK(trapOf(fiberResult) == TrapCode::Unreachable);
            CHECK(states == std::vector { FiberState::Suspended, FiberState::Finished });
            CHECK(isOpen == std::vector { false, false, false });
            REQUIRE(nested.size() == 2);
            CHECK(nested[0] == Result { 46U });
            CHECK(trapOf(nested[1]) == TrapCode::CallStackExhausted);
            REQUIRE(charged.size() == 2);
            CHECK(charged[0] > 0);
            CHECK(charged[1] == charged[0]);
            CHECK(runtimeOf(cases.store()).chargedStackValues() == 0);
            openLane(cases, row);
            CHECK(cases.callTyped("probe", 63) == Result { 63U });
            CHECK(trapOf(cases.callTyped("probe", 64)) == TrapCode::CallStackExhausted);
        }
    });
}

TEST_CASE("ExecutionContext.aFiberOutlivesTheTypedCallItStartedUnder")
{
    // #508: a typed call in the lane, whose host function starts a fiber that suspends in the guest, ends
    // while the fiber waits. The fiber's invocation stays in progress: the thread's later calls count its
    // frames, and a call on another thread resumes it to its end, its frames giving back what they took.
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    CAPTURE(row.name);
    onSettledStack([&] {
        auto cases = Interleaving { row };
        cases.makeTyped(TypedExports);
        openLane(cases, row);
        auto fiberResult = Result {};
        auto started = std::optional<FiberState> {};
        cases.hook = [&] {
            started = cases.first().start([&] { fiberResult = cases.call("dive", 10); });
        };
        CHECK(cases.callTyped("dive", 5) == Result { 5U });
        cases.hook = nullptr;
        REQUIRE(started == FiberState::Suspended);
        CHECK(cases.callTyped("probe", 52) == Result { 52U }); // 11 + 53 = 64.
        CHECK(trapOf(cases.callTyped("probe", 53)) == TrapCode::CallStackExhausted);
        auto resumed = std::optional<FiberState> {};
        cases.hook = [&] {
            resumed = cases.first().resume();
        };
        auto const onOther = onPreparedThread(cases.engine(), [&] { return cases.callTyped("dive", 1); });
        cases.hook = nullptr;
        REQUIRE(onOther.has_value());
        CHECK(*onOther == Result { 1U });
        CHECK(resumed == FiberState::Finished);
        CHECK(fiberResult == Result { 10U });
        CHECK(runtimeOf(cases.store()).chargedStackValues() == 0);
        openLane(cases, row);
        CHECK(cases.callTyped("probe", 63) == Result { 63U });
        CHECK(trapOf(cases.callTyped("probe", 64)) == TrapCode::CallStackExhausted);
    });
}

TEST_CASE("ExecutionContext.trapOnTheThreadKeepsTheSuspendedFibersFrames")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    auto cases = Interleaving { row };
    auto const held = cases.store().openInvocation();
    auto fiberResult = Result {};
    auto heldByFiber = uint64_t { 0 };
    auto started = std::optional<FiberState> {};
    // dive-then-trap(5)'s yield starts the fiber, whose dive(10) suspends; then it traps on the thread.
    cases.hook = [&] {
        auto const heldByThread = runtimeOf(cases.store()).chargedStackValues();
        started = cases.first().start([&] { fiberResult = cases.call("dive", 10); });
        heldByFiber = runtimeOf(cases.store()).chargedStackValues() - heldByThread;
    };
    CHECK(trapOf(cases.call("dive-then-trap", 5)) == TrapCode::Unreachable);
    cases.hook = nullptr;
    REQUIRE(started == FiberState::Suspended);
    REQUIRE(heldByFiber > 0);
    // The thread's frames gave back exactly what they took: the fiber's suspended frames stay charged.
    CHECK(runtimeOf(cases.store()).chargedStackValues() == heldByFiber);
    CHECK(cases.call("probe", 52) == Result { 52U });
    CHECK(trapOf(cases.call("probe", 53)) == TrapCode::CallStackExhausted);
    CHECK(cases.first().resume() == FiberState::Finished);
    CHECK(fiberResult == Result { 10U });
    CHECK(runtimeOf(cases.store()).chargedStackValues() == 0);
}

TEST_CASE("ExecutionContext.trapOnAFiberKeepsTheResumersFrames")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    auto cases = Interleaving { row };
    auto const held = cases.store().openInvocation();
    auto fiberResult = Result {};
    REQUIRE(cases.first().start([&] { fiberResult = cases.call("dive-then-trap", 5); })
            == FiberState::Suspended);
    // The thread's dive(20) yields; its hook resumes the fiber, which traps; the thread's frames return.
    auto resumed = std::optional<FiberState> {};
    cases.hook = [&] {
        resumed = cases.first().resume();
    };
    CHECK(cases.call("dive", 20) == Result { 20U });
    cases.hook = nullptr;
    CHECK(resumed == FiberState::Finished);
    CHECK(trapOf(fiberResult) == TrapCode::Unreachable);
    CHECK(runtimeOf(cases.store()).chargedStackValues() == 0);
    CHECK(cases.call("probe", 63) == Result { 63U });
}

TEST_CASE("ExecutionContext.nestedInvocationsArePerStack")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    auto cases = Interleaving { row };
    auto const held = cases.store().openInvocation();
    REQUIRE(cases.first().start([&] { std::ignore = cases.call("kick", std::nullopt, 0); })
            == FiberState::Suspended);
    CHECK(cases.call("nest", 2, 0).has_value()); // Three invocations on the thread: its own limit.
    CHECK(trapOf(cases.call("nest", 3, 0)) == TrapCode::CallStackExhausted);
    CHECK(cases.first().resume() == FiberState::Finished);
}

TEST_CASE("ExecutionContext.resumedFiberChargesTheCurrentEntrysSteps")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    // The baselines, each on a fresh store: kick alone, and the fiber's rest after its yield.
    auto const stepsKick = [&] {
        auto cases = Interleaving { row };
        REQUIRE(cases.call("kick", std::nullopt, 0).has_value());
        return cases.store().used(Limit::Steps);
    }();
    auto const stepsRest = [&] {
        auto cases = Interleaving { row };
        auto held = std::optional { cases.store().openInvocation() };
        REQUIRE(cases.first().start([&] { std::ignore = cases.call("dive", 3); }) == FiberState::Suspended);
        held.reset();
        auto const fresh = cases.store().openInvocation();
        REQUIRE(cases.first().resume() == FiberState::Finished);
        return cases.store().used(Limit::Steps);
    }();
    auto cases = Interleaving { row };
    {
        auto const held = cases.store().openInvocation();
        REQUIRE(cases.first().start([&] { std::ignore = cases.call("dive", 3); }) == FiberState::Suspended);
    }
    auto resumed = std::optional<FiberState> {};
    cases.hook = [&] {
        resumed = cases.first().resume();
    };
    REQUIRE(cases.call("kick", std::nullopt, 0).has_value());
    cases.hook = nullptr;
    CHECK(resumed == FiberState::Finished);
    CHECK(cases.store().used(Limit::Steps) == stepsKick + stepsRest);
}

TEST_CASE("ExecutionContext.interleavedCallsReturnTheirOwnResults")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    auto cases = Interleaving { row };
    auto const held = cases.store().openInvocation();
    auto three = Result {};
    auto seven = Result {};
    REQUIRE(cases.first().start([&] { three = cases.call("dive", 3); }) == FiberState::Suspended);
    REQUIRE(cases.second().start([&] { seven = cases.call("dive", 7); }) == FiberState::Suspended);
    CHECK(cases.call("probe", 5) == Result { 5U });
    CHECK(cases.second().resume() == FiberState::Finished);
    CHECK(cases.first().resume() == FiberState::Finished);
    CHECK(three == Result { 3U });
    CHECK(seven == Result { 7U });
    CHECK(runtimeOf(cases.store()).chargedStackValues() == 0);
    CHECK(cases.call("probe", 63) == Result { 63U });
}

TEST_CASE("ExecutionContext.interruptWhileSuspendedTrapsOnResume")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    auto cases = Interleaving { row };
    auto const held = cases.store().openInvocation();
    auto result = Result {};
    REQUIRE(cases.first().start([&] { result = cases.call("dive", 4); }) == FiberState::Suspended);
    cases.store().interrupter()->interrupt();
    CHECK(cases.first().resume() == FiberState::Finished);
    CHECK(trapOf(result) == TrapCode::Interrupted);
}

TEST_CASE("ExecutionContext.deterministicEntryOnASmallFiberIsRefused")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    if (row.engine != ExecutionEngine::Compiled)
        SKIP("the native stack grant is the compiled engine's");
    // Few stack values, so that the grant requiredNativeStack() asks of them is DeterministicGrant, which the
    // thread's own stack holds (the default 4 Mi values would ask for more than any thread has).
    auto cases =
        Interleaving { row,
                       StoreLimits { .maxCallDepth = 64, .maxStackValues = 4096, .maxNestedInvocations = 3 },
                       ExecutionMode::Deterministic };
    // The grant (1 MiB) does not fit the fiber's 256 KiB: refused before any poll, not faulted on its guard.
    auto small = FiberDriver { runtimeOf(cases.store()), cases.stacks(), uint64_t { 256 } * 1024 };
    auto const held = cases.store().openInvocation();
    auto result = Result {};
    CHECK(small.start([&] { result = cases.call("probe", 1); }) == FiberState::Finished);
    CHECK(trapOf(result) == TrapCode::CallStackExhausted);
    CHECK(cases.store().used(Limit::Steps) == 0);
    // A thread's own stack that holds the grant has the room: one of a stack sized for it, since the test
    // thread's need not (Windows reserves its main thread 1 MiB).
    auto onThread = Result {};
    REQUIRE(isoline::runtime::testing::runOnSmallStack(4 * DeterministicGrant, [&] {
                onThread = cases.call("probe", 1);
            }).has_value());
    CHECK(onThread == Result { 1U });
}

TEST_CASE("ExecutionContext.guardPageTrapOnAFiberResumedOnAnotherThread")
{
    // D7: the fault of an access past the memory, on a fiber suspended on the test thread and resumed on
    // another, is the guest's trap there, not a crash: the resuming thread prepared itself (an alternate
    // signal stack for the handler), as an embedder must (P12 item 21).
    isoline::fiber::testing::requireFiberBackends();
    // The build first: a build without guard pages (a sanitizer's) never looks for a row.
    if (!BuildRunsGuardPages)
        SKIP("this build runs no guard-page code");
    auto const guarded = std::ranges::find_if(
        engineRowsWithGuardPages(), [](EngineRow const& row) { return row.guardPages.has_value(); });
    if (guarded == engineRowsWithGuardPages().end())
        SKIP("this build runs no guard-page code");
    // A memory cap of 1 MiB, as the guard-page cases reserve for.
    auto cases = Interleaving {
        *guarded,
        StoreLimits { .maxCallDepth = 64, .maxNestedInvocations = 3, .maxMemoryBytes = uint64_t { 1 } << 20 }
    };
    auto const held = cases.store().openInvocation();
    auto result = Result {};
    REQUIRE(cases.first().start([&] { result = cases.call("dive-then-load", 5); }) == FiberState::Suspended);
    auto const resumed = onPreparedThread(cases.engine(), [&] { return cases.first().resume(); });
    REQUIRE(resumed.has_value());
    CHECK(*resumed == FiberState::Finished);
    CHECK(trapOf(result) == TrapCode::OutOfBoundsMemoryAccess);
    CHECK(runtimeOf(cases.store()).chargedStackValues() == 0);
    CHECK(cases.call("probe", 63) == Result { 63U });
}

TEST_CASE("ExecutionContext.sweepSeesSuspendedRoots")
{
    // An exception a guest suspended on a fiber holds in a local survives the sweeps that calls on the thread
    // run meanwhile: the sweep walks every stack's frames, suspended ones included (P12 item 13), a compiled
    // one's from the exit frame its stack parked as it waited, never from the one the thread's invocations
    // left in the execution state (#238). The yield is the component runtime's own, which holds no sweep off.
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    // Room for two: the held one, and one churn makes; every further churn sweeps the last away.
    auto cases =
        Interleaving { row,
                       StoreLimits { .maxCallDepth = 64, .maxNestedInvocations = 3, .maxExceptions = 2 },
                       ExecutionMode::Production,
                       GuestSpec { .text = ExceptionGuest,
                                   .exports = ExceptionGuestExports,
                                   .hostOrigin = isoline::runtime::HostOrigin::Component } };
    auto const held = cases.store().openInvocation();
    auto result = Result {};
    REQUIRE(cases.first().start([&] { result = cases.call("hold", 42); }) == FiberState::Suspended);
    for (auto const payload: std::views::iota(uint32_t { 1 }, uint32_t { 5 }))
        CHECK(cases.call("churn", payload) == Result { payload });
    CHECK(cases.first().resume() == FiberState::Finished);
    CHECK(result == Result { 42U });
}

TEST_CASE("ExecutionContext.nestedCompiledEntryRunsUnderItsOwnStacksLimit")
{
    // A compiled entry nested on the thread's stack while a fiber's compiled frames are suspended runs under
    // the native stack limit the thread's outermost entry set, not under the fiber's, which the fiber's entry
    // left in the execution state (P12 D6; Wasmtime swaps its stack limit at every resume and suspend). Each
    // check catches one order of the two stacks: under the limit of a fiber stack above the thread's, the
    // shallow call is refused; under one below it, the deep call runs past the thread's native grant.
    isoline::fiber::testing::requireFiberBackends();
    auto const compiled = std::ranges::find(engineRows(), ExecutionEngine::Compiled, &EngineRow::engine);
    if (compiled == engineRows().end())
        SKIP("this host runs no compiled code");
    // A call depth the native grant (1 MiB) runs out long before.
    constexpr auto DeepCall = uint32_t { 100'000 };
    auto cases =
        Interleaving { *compiled, StoreLimits { .maxCallDepth = DeepCall + 64, .maxNestedInvocations = 3 } };
    auto const held = cases.store().openInvocation();
    auto fiberResult = Result {};
    auto started = std::optional<FiberState> {};
    auto shallow = Result {};
    auto deep = Result {};
    // kick's yield starts the fiber, whose compiled dive(3) suspends; then the thread enters compiled code.
    cases.hook = [&] {
        started = cases.first().start([&] { fiberResult = cases.call("dive", 3); });
        shallow = cases.call("probe", 1);
        deep = cases.call("probe", DeepCall);
    };
    REQUIRE(cases.call("kick", std::nullopt, 0).has_value());
    cases.hook = nullptr;
    REQUIRE(started == FiberState::Suspended);
    CHECK(shallow == Result { 1U });
    CHECK(trapOf(deep) == TrapCode::CallStackExhausted);
    CHECK(cases.first().resume() == FiberState::Finished);
    CHECK(fiberResult == Result { 3U });
    CHECK(runtimeOf(cases.store()).chargedStackValues() == 0);
}

TEST_CASE("ExecutionContext.sweepAfterAResumedFiberReturnedWalksTheThreadsInvocation")
{
    // P12 item 13: a fiber's invocation suspends; one on the thread begins, and its yield resumes the fiber,
    // which returns; then the thread's invocation allocates past a full arena, and the sweep walks it. Its
    // depth is its own stack's, which the fiber's return left as it was. The host functions are the component
    // runtime's own, which hold no sweep off.
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    auto cases =
        Interleaving { row,
                       StoreLimits { .maxCallDepth = 64, .maxNestedInvocations = 3, .maxExceptions = 1 },
                       ExecutionMode::Production,
                       GuestSpec { .text = AllocGuest,
                                   .exports = AllocGuestExports,
                                   .hostOrigin = isoline::runtime::HostOrigin::Component } };
    auto const held = cases.store().openInvocation();
    REQUIRE(cases.first().start([&] { std::ignore = cases.call("kick", std::nullopt, 0); })
            == FiberState::Suspended);
    auto resumed = std::optional<FiberState> {};
    cases.hook = [&] {
        resumed = cases.first().resume();
    };
    CHECK(cases.call("alloc-after-yield", 7) == Result { 7U });
    cases.hook = nullptr;
    CHECK(resumed == FiberState::Finished);
}

TEST_CASE("ExecutionContext.sweepWalksCompiledInvocationsNestedOnOneStack")
{
    // A compiled invocation nested on one stack under the component runtime's own host function: the outer
    // invocation's frames are walked from the exit frame it parked in its host call, the execution state's
    // then the nested one's (P12 D6, #238), so an allocation past the full arena sweeps on every engine, as
    // one not nested does.
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    auto cases =
        Interleaving { row,
                       StoreLimits { .maxCallDepth = 64, .maxNestedInvocations = 3, .maxExceptions = 1 },
                       ExecutionMode::Production,
                       GuestSpec { .text = AllocGuest,
                                   .exports = AllocGuestExports,
                                   .hostOrigin = isoline::runtime::HostOrigin::Component } };
    auto const held = cases.store().openInvocation();
    CHECK(cases.call("nest", 1, 0).has_value());
    CHECK(cases.call("nest", 0, 0).has_value());
}

TEST_CASE("ExecutionContext.fiberHostUnderAnotherRoundingEntersUnderTheDefaults")
{
    // Host code on a fiber that changes the rounding mode and calls into the guest: the invocation on the
    // fiber's context pins the IEEE defaults as one on the thread's own does (InvocationScope), and gives the
    // host its rounding back when it returns.
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    auto cases = Interleaving { row };
    auto const held = cases.store().openInvocation();
    auto result = Result {};
    auto hostAfterwards = FE_TONEAREST;
    CHECK(cases.first().start([&] {
        std::fesetround(FE_DOWNWARD);
        result = cases.call("ratio", 3);
        hostAfterwards = std::fegetround();
        std::fesetround(FE_TONEAREST);
    }) == FiberState::Finished);
    CHECK(hostAfterwards == FE_DOWNWARD);
    // 1 / 3 rounded to nearest; downward it would be 0x3eaaaaaa.
    CHECK(result == Result { 0x3eaaaaabU });
}

TEST_CASE("ExecutionContext.fiberHostsRoundingStaysOffTheThread")
{
    // D7: a thread in the IEEE defaults starts a fiber whose host function leaves another rounding mode at
    // its suspend. The switch onto the fiber had nothing to switch on the way in, and still gives the thread
    // its own environment back when the fiber suspends: the fiber's host rounding never reaches the thread.
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    auto cases = Interleaving { row };
    auto const held = cases.store().openInvocation();
    auto result = Result {};
    REQUIRE(std::fegetround() == FE_TONEAREST);
    cases.suspending = [] {
        std::fesetround(FE_DOWNWARD);
    };
    auto const started = cases.first().start([&] { result = cases.call("third", 3); });
    auto const threadAfterwards = std::fegetround();
    std::fesetround(FE_TONEAREST);
    cases.suspending = nullptr;
    REQUIRE(started == FiberState::Suspended);
    CHECK(threadAfterwards == FE_TONEAREST);
    CHECK(cases.first().resume() == FiberState::Finished);
    CHECK(std::fegetround() == FE_TONEAREST);
    // 1 / 3 rounded to nearest; downward it would be 0x3eaaaaaa.
    CHECK(result == Result { 0x3eaaaaabU });
}

TEST_CASE("ExecutionContext.reentryOnAFiberNestsOnItsOwnStack")
{
    // Host functions on a fiber re-enter the guest: the nested entries of every engine on a fiber's context
    // (CompiledExecutor::enter() with entries on that stack already), which suspend there while the thread
    // nests its own up to its own limit; on the fiber, as on the thread, a fourth is refused.
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    auto cases = Interleaving { row };
    auto const held = cases.store().openInvocation();
    auto nested = Result {};
    REQUIRE(cases.first().start([&] { nested = cases.call("nest", 2, 0); }) == FiberState::Suspended);
    CHECK(cases.call("nest", 2, 0).has_value());
    CHECK(trapOf(cases.call("nest", 3, 0)) == TrapCode::CallStackExhausted);
    CHECK(cases.first().resume() == FiberState::Finished);
    CHECK(nested == Result { 0U });
    auto refused = Result {};
    CHECK(cases.second().start([&] { refused = cases.call("nest", 3, 0); }) == FiberState::Finished);
    CHECK(trapOf(refused) == TrapCode::CallStackExhausted);
    CHECK(runtimeOf(cases.store()).chargedStackValues() == 0);
    CHECK(cases.call("probe", 63) == Result { 63U });
}

namespace
{

/// One store-wide budget a guest on a fiber exhausts while another fiber's frames wait suspended.
struct FiberExhaustion
{
    std::string_view name; ///< The budget.
    StoreLimits limits;    ///< The store's limits, the budget among them.
    uint32_t depth = 0;    ///< probe's argument on the fiber, past the budget.
    TrapCode trap {};      ///< What the call on the fiber traps with.
};

constexpr auto FiberExhaustions = std::to_array<FiberExhaustion>({
    { .name = "steps",
      .limits = StoreLimits { .maxCallDepth = 64, .maxNestedInvocations = 3, .maxSteps = 40 },
      .depth = 50,
      .trap = TrapCode::StepLimitExceeded },
    { .name = "stack values",
      .limits = StoreLimits { .maxCallDepth = 1000, .maxStackValues = 256, .maxNestedInvocations = 3 },
      .depth = 200,
      .trap = TrapCode::CallStackExhausted },
    { .name = "call depth",
      .limits = StoreLimits { .maxCallDepth = 64, .maxNestedInvocations = 3 },
      .depth = 60,
      .trap = TrapCode::CallStackExhausted },
});

} // namespace

TEST_CASE("ExecutionContext.budgetExhaustedOnAFiberTraps")
{
    // The store-wide budgets bound a guest on a fiber as one on the thread: steps, stack values and the call
    // depth, which the suspended frames of the first fiber count towards. The trap gives back exactly what
    // the trapped call took.
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    auto const exhaustion = GENERATE(from_range(FiberExhaustions));
    CAPTURE(exhaustion.name);
    auto cases = Interleaving { row, exhaustion.limits };
    auto held = std::optional { cases.store().openInvocation() };
    auto waiting = Result {};
    REQUIRE(cases.first().start([&] { waiting = cases.call("dive", 4); }) == FiberState::Suspended);
    auto const charged = runtimeOf(cases.store()).chargedStackValues();
    auto exhausted = Result {};
    CHECK(cases.second().start([&] { exhausted = cases.call("probe", exhaustion.depth); })
          == FiberState::Finished);
    CHECK(trapOf(exhausted) == exhaustion.trap);
    CHECK(runtimeOf(cases.store()).chargedStackValues() == charged);
    // A fresh host entry's budget resumes the waiting fiber, which returns.
    held.reset();
    held.emplace(cases.store().openInvocation());
    CHECK(cases.first().resume() == FiberState::Finished);
    CHECK(waiting == Result { 4U });
    CHECK(runtimeOf(cases.store()).chargedStackValues() == 0);
}

TEST_CASE("ExecutionContext.deepRecursionOnASmallFiberTrapsAtItsNativeLimit")
{
    // Production: the native stack limit of compiled code on a fiber comes from the fiber's own range, so
    // that a recursion the call depth allows traps on a small fiber, before its guard page.
    isoline::fiber::testing::requireFiberBackends();
    auto const compiled = std::ranges::find(engineRows(), ExecutionEngine::Compiled, &EngineRow::engine);
    if (compiled == engineRows().end())
        SKIP("this host runs no compiled code");
    constexpr auto DeepCall = uint32_t { 100'000 };
    auto cases =
        Interleaving { *compiled, StoreLimits { .maxCallDepth = DeepCall + 64, .maxNestedInvocations = 3 } };
    auto small = FiberDriver { runtimeOf(cases.store()), cases.stacks(), uint64_t { 256 } * 1024 };
    auto const held = cases.store().openInvocation();
    auto deep = Result {};
    auto shallow = Result {};
    CHECK(small.start([&] {
        deep = cases.call("probe", DeepCall);
        shallow = cases.call("probe", 1);
    }) == FiberState::Finished);
    CHECK(trapOf(deep) == TrapCode::CallStackExhausted);
    CHECK(shallow == Result { 1U });
    CHECK(runtimeOf(cases.store()).chargedStackValues() == 0);
}

namespace
{

/// The errno a thread last set, read through a pointer the optimizer cannot see through, so that no read is
/// folded across a fiber switch (as Fiber_test's readThreadId()).
int (*volatile readErrno)() = [] {
    return errno;
};

/// Whose errno the code on a fiber reads.
enum class ErrnoOwner : uint8_t
{
    RunningThread, ///< The thread's that runs the fiber now: the C library keeps it in thread-local storage.
    Fiber,         ///< The fiber's own, wherever it runs.
};

/// Whose errno the code on a fiber of @p backend reads. The Windows C runtime (the UCRT) keeps its per-thread
/// data, errno included, in fiber-local storage (FlsAlloc), which CreateFiberEx gives each fiber afresh: a
/// fiber's errno travels with it, as nothing thread-affine does.
/// @param backend The backend.
/// @return The owner.
[[nodiscard]] constexpr ErrnoOwner errnoOwnerOf(isoline::fiber::FiberBackend backend) noexcept
{
    switch (backend)
    {
        case isoline::fiber::FiberBackend::WindowsFiber: return ErrnoOwner::Fiber;
        case isoline::fiber::FiberBackend::None:
        case isoline::fiber::FiberBackend::Switch:
        case isoline::fiber::FiberBackend::UContext: return ErrnoOwner::RunningThread;
    }
    return ErrnoOwner::RunningThread;
}

} // namespace

TEST_CASE("ExecutionContext.migratedFiberSeesTheResumingThreadsEnvironment")
{
    // D7: a fiber suspended on one thread and resumed on another sees the resuming thread's errno (its own
    // on Windows, whose C runtime keeps errno per fiber), and the guest the IEEE defaults whatever
    // floating-point environment that thread runs under: the resume's ExecutionContextSwitch and the host
    // function's return (HostCallScope) pin them, as the fiber switch itself carries no floating-point
    // control. Run under ThreadSanitizer too (clang-tsan), which sees the migration as the fiber annotations
    // describe it.
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    auto cases = Interleaving { row };
    auto const held = cases.store().openInvocation();
    auto result = Result {};
    auto seenErrno = 0;
    cases.resumed = [&] {
        seenErrno = readErrno();
    };
    errno = EDOM;
    REQUIRE(cases.first().start([&] {
        errno = EILSEQ;
        result = cases.call("third", 3);
    }) == FiberState::Suspended);
    auto const resumed = onPreparedThread(cases.engine(), [&] {
        errno = ERANGE;
        std::fesetround(FE_DOWNWARD);
        auto const state = cases.first().resume();
        std::fesetround(FE_TONEAREST);
        return state;
    });
    REQUIRE(resumed.has_value());
    CHECK(*resumed == FiberState::Finished);
    switch (errnoOwnerOf(isoline::fiber::hostFiberBackend()))
    {
        case ErrnoOwner::RunningThread: CHECK(seenErrno == ERANGE); break;
        case ErrnoOwner::Fiber: CHECK(seenErrno == EILSEQ); break;
    }
    // 1 / 3 rounded to nearest; downward it would be 0x3eaaaaaa.
    CHECK(result == Result { 0x3eaaaaabU });
}

TEST_CASE("ExecutionContext.migratedFiberLeavesEachThreadItsOwnEnvironment")
{
    // D7: the floating-point scope belongs to the thread's own outermost entry, the switch onto the fiber
    // (ExecutionContextSwitch), not to the invocation on the fiber: the thread that started the fiber has its
    // environment back when the fiber suspends, and the thread that resumed it on another thread its own when
    // the fiber ends, never the starter's.
    isoline::fiber::testing::requireFiberBackends();
    auto const row = GENERATE(from_range(engineRows()));
    auto cases = Interleaving { row };
    auto const held = cases.store().openInvocation();
    auto result = Result {};
    std::fesetround(FE_UPWARD);
    auto const started = cases.first().start([&] { result = cases.call("third", 3); });
    auto const starterAfterwards = std::fegetround();
    std::fesetround(FE_TONEAREST);
    REQUIRE(started == FiberState::Suspended);
    auto resumerAfterwards = FE_TONEAREST;
    auto const resumed = onPreparedThread(cases.engine(), [&] {
        std::fesetround(FE_DOWNWARD);
        auto const state = cases.first().resume();
        resumerAfterwards = std::fegetround();
        std::fesetround(FE_TONEAREST);
        return state;
    });
    REQUIRE(resumed.has_value());
    CHECK(*resumed == FiberState::Finished);
    CHECK(starterAfterwards == FE_UPWARD);
    CHECK(resumerAfterwards == FE_DOWNWARD);
    // 1 / 3 rounded to nearest, whatever either thread rounds by.
    CHECK(result == Result { 0x3eaaaaabU });
}

namespace
{

/// Ends the process at the check that a host function returns on the context it was called on
/// (runtime::callHostFunction()), on @p engine's first row: kick's yield switches the store to a fiber's
/// context and returns with the switch still held, so that the guest would go on under another stack's state.
void hostReturnsOnAnotherContext(ExecutionEngine engine)
{
    isoline::fiber::testing::requireFiberBackends();
    auto const row = std::ranges::find(engineRows(), engine, &EngineRow::engine);
    if (row == engineRows().end())
        SKIP("this host runs no such engine");
    isoline::runtime::testing::endAtContractViolation();
    auto cases = Interleaving { *row };
    auto heldSwitch = std::optional<isoline::runtime::ExecutionContextSwitch> {};
    cases.hook = [&] {
        heldSwitch.emplace(runtimeOf(cases.store()), cases.first().context());
    };
    std::ignore = cases.call("kick", std::nullopt, 0);
}

} // namespace

TEST_CASE("Contract.ExecutionContext.hostReturningOnAnotherContext", "[.contract]")
{
    hostReturnsOnAnotherContext(ExecutionEngine::Compiled);
    FAIL("SURVIVED: a host function returned on another context");
}

TEST_CASE("Contract.ExecutionContext.interpretedHostReturningOnAnotherContext", "[.contract]")
{
    hostReturnsOnAnotherContext(ExecutionEngine::Interpreter);
    FAIL("SURVIVED: a host function returned on another context");
}

TEST_CASE("Contract.ExecutionContext.referenceHostReturningOnAnotherContext", "[.contract]")
{
    hostReturnsOnAnotherContext(ExecutionEngine::Reference);
    FAIL("SURVIVED: a host function returned on another context");
}
