// SPDX-License-Identifier: Apache-2.0
// Async lift and lower, task.return and the two loops of P12 D10 (Task 4c): each component is written in the
// text format, loaded with the async features, and called on every engine.
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/canonical/LiftLower.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/HandleTable.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/component/runtime/testing/Concurrency.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>

using isoline::component::ComponentFeatureSet;
using isoline::component::canonical::TrapCode;
using isoline::component::canonical::ValueBuilder;
using isoline::component::canonical::Values;
using isoline::component::runtime::ActiveCall;
using isoline::component::runtime::CallError;
using isoline::component::runtime::ComponentStore;
using isoline::component::runtime::FiberPolicy;
using isoline::component::runtime::InstantiationFailureKind;
using isoline::component::runtime::StoreState;
using isoline::component::runtime::WaitableEntry;
using isoline::component::runtime::WaitableSet;
using isoline::component::runtime::WaitableSetEntry;
using isoline::component::runtime::testing::asyncOptions;
using isoline::component::runtime::testing::call;
using isoline::component::runtime::testing::componentOfText;
using isoline::component::runtime::testing::concurrencyOf;
using isoline::component::runtime::testing::embedderFailure;
using isoline::component::runtime::testing::Engines;
using isoline::component::runtime::testing::guestToGuest;
using isoline::component::runtime::testing::Harness;
using isoline::component::runtime::testing::HarnessOptions;
using isoline::component::runtime::testing::hostFunction;
using isoline::component::runtime::testing::importsOf;
using isoline::component::runtime::testing::trapCodeOf;
using isoline::component::runtime::testing::u32Result;

namespace
{

/// A harness of @p text on @p engine, the async features on, its calls on fibers by @p fibers.
[[nodiscard]] Harness asyncHarness(std::string_view text,
                                   isoline::api::ExecutionEngine engine,
                                   FiberPolicy fibers = FiberPolicy::Static)
{
    return Harness { componentOfText(text), asyncOptions(engine, fibers) };
}

// Catch2's assertions throw, and a host function runs inside noexcept frames: each host function below
// fails the call instead (a host failure), which the test asserts on once the call returned.

/// The instance the running component thread's task belongs to; none off a thread.
[[nodiscard]] std::optional<uint32_t> currentInstance(ComponentStore& store)
{
    auto const* thread = store.currentThread();
    if (thread == nullptr)
        return std::nullopt;
    return thread->task().instance();
}

/// A host function `func() -> u32` that adds a new waitable set to its calling instance's table, as
/// `waitable-set.new` will (Task 5), and returns its index.
/// @param made Where it keeps the set it made, when given.
[[nodiscard]] auto waitableSetNew(WaitableSet** made = nullptr)
{
    return hostFunction([made](ComponentStore& store,
                               Values const&,
                               ValueBuilder& results) -> std::expected<void, isoline::api::HostFailure> {
        auto const instance = currentInstance(store);
        if (!instance)
            return std::unexpected { embedderFailure(1) };
        auto set = store.waitables().createSet();
        if (!set)
            return std::unexpected { embedderFailure(2) };
        auto index = store.instanceState(*instance).handles.add(WaitableSetEntry { &set->get() });
        if (!index)
            return std::unexpected { embedderFailure(3) };
        if (made != nullptr)
            *made = &set->get();
        results.scalar(*index);
        return {};
    });
}

/// A host function `func(waitable: u32, set: u32)` that joins the waitable at one index of its calling
/// instance's table to the set at the other, as `waitable.join` will (Task 5).
[[nodiscard]] auto waitableJoin()
{
    return hostFunction([](ComponentStore& store,
                           Values const& args,
                           ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> {
        auto const instance = currentInstance(store);
        if (!instance)
            return std::unexpected { embedderFailure(1) };
        auto& handles = store.instanceState(*instance).handles;
        auto const set = handles.get(args.root(1).scalar<uint32_t>());
        auto const waitable = handles.get(args.root(0).scalar<uint32_t>());
        if (!set || !waitable)
            return std::unexpected { embedderFailure(2) };
        auto const* const setEntry = std::get_if<WaitableSetEntry>(&set->get());
        auto const* const waitableEntry = std::get_if<WaitableEntry>(&waitable->get());
        if (setEntry == nullptr || waitableEntry == nullptr)
            return std::unexpected { embedderFailure(3) };
        waitableEntry->waitable->join(setEntry->set);
        return {};
    });
}

/// A component exporting `f: async func() -> u32`, lifted with a callback: @p body is the core function's,
/// @p callback the callback's, both with `$task.return` (param i32) and `$set-new` (result i32) in scope.
[[nodiscard]] std::string callbackComponent(std::string_view body,
                                            std::string_view callback = "unreachable",
                                            std::string_view taskReturnOptions = "",
                                            std::string_view liftOptions = "")
{
    return std::string { R"((component
      (import "set-new" (func $set-new (result u32)))
      (core func $set-new (canon lower (func $set-new)))
      (core func $task.return (canon task.return (result u32) )" }
           + std::string { taskReturnOptions } + R"())
      (core module $m
        (import "" "task.return" (func $task.return (param i32)))
        (import "" "set-new" (func $set-new (result i32)))
        (func (export "f") (result i32) )"
           + std::string { body } + R"()
        (func (export "cb") (param $code i32) (param $p1 i32) (param $p2 i32) (result i32) )"
           + std::string { callback } + R"())
      (core instance $i (instantiate $m (with "" (instance (export "task.return" (func $task.return))
                                                           (export "set-new" (func $set-new))))))
      (func (export "f") async (result u32)
        (canon lift (core func $i "f") async (callback (core func $i "cb")) )"
           + std::string { liftOptions } + R"())))";
}

/// Calls the export `f` of @p text's root instance, its import `set-new` satisfied.
[[nodiscard]] isoline::component::runtime::testing::CallOutcome callF(Harness& harness)
{
    auto const instance = harness.instance(importsOf({ waitableSetNew() }));
    return call(*harness.store, instance, "f");
}

/// A component whose root lowers `g` of a nested $G synchronously into a sync-typed export `f`: G's `g:
/// async func() -> u32` callback-WAITs on a set of its own, which no event ever reaches.
constexpr auto SyncCallerOfNeverResolving = std::string_view { R"((component
  (import "set-new" (func $set-new (result u32)))
  (component $G
    (import "set-new" (func $set-new (result u32)))
    (core func $set-new (canon lower (func $set-new)))
    (core module $m
      (import "" "set-new" (func $set-new (result i32)))
      (func (export "g") (result i32) (i32.or (i32.shl (call $set-new) (i32.const 4)) (i32.const 2)))
      (func (export "cb") (param i32 i32 i32) (result i32) unreachable))
    (core instance $i (instantiate $m (with "" (instance (export "set-new" (func $set-new))))))
    (func (export "g") async (result u32) (canon lift (core func $i "g") async (callback (core func $i "cb")))))
  (instance $g (instantiate $G (with "set-new" (func $set-new))))
  (core func $g (canon lower (func $g "g")))
  (core module $m
    (import "" "g" (func $g (result i32)))
    (func (export "f") (result i32) (call $g)))
  (core instance $i (instantiate $m (with "" (instance (export "g" (func $g))))))
  (func (export "f") (result u32) (canon lift (core func $i "f"))))
)" };

} // namespace

TEST_CASE("AsyncCalls.callbackLiftReturnsViaTaskReturn")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness =
        asyncHarness(callbackComponent("(call $task.return (i32.const 42)) (i32.const 0)"), engine);
    CHECK(u32Result(callF(harness)) == 42);
    CHECK(harness.store->scheduler().liveThreads() == 0);
}

TEST_CASE("AsyncCalls.stackfulLiftReturns")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(R"((component
      (core func $task.return (canon task.return (result u32)))
      (core module $m
        (import "" "task.return" (func $task.return (param i32)))
        (func (export "f") (call $task.return (i32.const 42))))
      (core instance $i (instantiate $m (with "" (instance (export "task.return" (func $task.return))))))
      (func (export "f") async (result u32) (canon lift (core func $i "f") async))))",
                                engine);
    CHECK(u32Result(call(*harness.store, harness.instance(), "f")) == 42);
    CHECK(harness.store->scheduler().liveThreads() == 0);
}

TEST_CASE("AsyncCalls.asyncLowerReturnsSubtaskHandle")
{
    // The caller lowers g async: g YIELDs, so the lower returns Started with g's subtask at index 1; the
    // caller joins it to a set of its own and WAITs, and its callback sees g's resolution. Its result packs
    // the lower's status, then the event's code, index and state.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(R"((component
      (import "set-new" (func $set-new (result u32)))
      (import "join" (func $join (param "w" u32) (param "s" u32)))
      (component $G
        (core func $task.return (canon task.return))
        (core module $m
          (import "" "task.return" (func $task.return))
          (func (export "g") (result i32) (i32.const 1))
          (func (export "cb") (param i32 i32 i32) (result i32) (call $task.return) (i32.const 0)))
        (core instance $i (instantiate $m (with "" (instance (export "task.return" (func $task.return))))))
        (func (export "g") async (canon lift (core func $i "g") async (callback (core func $i "cb")))))
      (instance $g (instantiate $G))
      (core func $g (canon lower (func $g "g") async))
      (core func $set-new (canon lower (func $set-new)))
      (core func $join (canon lower (func $join)))
      (core func $task.return (canon task.return (result u32)))
      (core module $m
        (import "" "g" (func $g (result i32)))
        (import "" "set-new" (func $set-new (result i32)))
        (import "" "join" (func $join (param i32 i32)))
        (import "" "task.return" (func $task.return (param i32)))
        (global $status (mut i32) (i32.const 0))
        (global $set (mut i32) (i32.const 0))
        (func (export "f") (result i32)
          (global.set $status (call $g))
          (global.set $set (call $set-new))
          (call $join (i32.shr_u (global.get $status) (i32.const 4)) (global.get $set))
          (i32.or (i32.shl (global.get $set) (i32.const 4)) (i32.const 2)))
        (func (export "cb") (param $code i32) (param $p1 i32) (param $p2 i32) (result i32)
          (call $task.return
            (i32.or (i32.shl (global.get $status) (i32.const 16))
              (i32.or (i32.shl (local.get $code) (i32.const 8))
                (i32.or (i32.shl (local.get $p1) (i32.const 4)) (local.get $p2)))))
          (i32.const 0)))
      (core instance $i (instantiate $m (with "" (instance (export "g" (func $g))
                                                           (export "set-new" (func $set-new))
                                                           (export "join" (func $join))
                                                           (export "task.return" (func $task.return))))))
      (func (export "f") async (result u32) (canon lift (core func $i "f") async (callback (core func $i "cb"))))))",
                                engine);
    auto const instance = harness.instance(importsOf({ waitableSetNew(), waitableJoin() }));
    auto const result = u32Result(call(*harness.store, instance, "f"));
    // Started (1) at index 1; then Event{Subtask, 1, Returned}.
    CHECK(result >> 16U == ((1U << 4U) | 1U));
    CHECK(((result >> 8U) & 0xFFU) == 1U);
    CHECK(((result >> 4U) & 0xFU) == 1U);
    CHECK((result & 0xFU) == 2U);
    CHECK(harness.store->scheduler().liveThreads() == 0);
}

TEST_CASE("AsyncCalls.syncCalleeThatBlocksTrapsBlockSync")
{
    // f is sync-typed: its loop runs only its own instance's threads, and none is ready while g waits.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(SyncCallerOfNeverResolving, engine);
    auto const instance = harness.instance(importsOf({ waitableSetNew() }));
    auto const outcome = call(*harness.store, instance, "f");
    CHECK(trapCodeOf(outcome) == TrapCode::BlockSync);
    CHECK(harness.store->state() == StoreState::LockedDown);
    // f's thread, blocked in its lower, and g's, waiting on its set: both unwound at the lockdown (D13).
    CHECK(harness.store->scheduler().liveThreads() == 0);
}

TEST_CASE("AsyncCalls.asyncExportWithNothingReadyTrapsDeadlock")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(
        callbackComponent("(i32.or (i32.shl (call $set-new) (i32.const 4)) (i32.const 2))"), engine);
    auto const outcome = callF(harness);
    CHECK(trapCodeOf(outcome) == TrapCode::Deadlock);
    CHECK(harness.store->state() == StoreState::LockedDown);
}

TEST_CASE("AsyncCalls.unsupportedCallbackCode")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(callbackComponent("(i32.const 3)"), engine);
    CHECK(trapCodeOf(callF(harness)) == TrapCode::CallbackCode);
}

TEST_CASE("AsyncCalls.taskReturnTwiceTraps")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness =
        asyncHarness(callbackComponent(
                         "(call $task.return (i32.const 1)) (call $task.return (i32.const 2)) (i32.const 0)"),
                     engine);
    CHECK(trapCodeOf(callF(harness)) == TrapCode::TaskResolved);
}

TEST_CASE("AsyncCalls.taskReturnWrongOptions")
{
    // The lift's string encoding is UTF-16; task.return's is the default, UTF-8.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(
        callbackComponent(
            "(call $task.return (i32.const 1)) (i32.const 0)", "unreachable", "", "string-encoding=utf16"),
        engine);
    CHECK(trapCodeOf(callF(harness)) == TrapCode::TaskReturnMismatch);
}

TEST_CASE("AsyncCalls.exitWithoutResolving")
{
    // component-model 9ff90fd: a task whose last thread exits unresolved is left so, no trap where it exits;
    // the host waiting for it waits for what nothing can bring.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(callbackComponent("(i32.const 0)"), engine);
    CHECK(trapCodeOf(callF(harness)) == TrapCode::Deadlock);
}

TEST_CASE("AsyncCalls.startFunctionBlockingTraps")
{
    // dont-block-start's first case, its `waitable-set.wait` a sync lower of an async import that blocks:
    // instantiation runs on the host's stack, where nothing may block.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(R"((component
      (component $G
        (core module $m
          (func (export "g") (result i32) (i32.const 1))
          (func (export "cb") (param i32 i32 i32) (result i32) (i32.const 1)))
        (core instance $i (instantiate $m))
        (func (export "g") async (canon lift (core func $i "g") async (callback (core func $i "cb")))))
      (instance $g (instantiate $G))
      (core func $g (canon lower (func $g "g")))
      (core module $m
        (import "" "g" (func $g))
        (func $start (call $g))
        (start $start))
      (core instance (instantiate $m (with "" (instance (export "g" (func $g))))))))",
                                engine);
    auto const instantiated = harness.instantiate();
    REQUIRE_FALSE(instantiated.has_value());
    CHECK(instantiated.error().kind == InstantiationFailureKind::Trap);
    auto const* trap = std::get_if<isoline::component::canonical::Trap>(&instantiated.error().detail);
    REQUIRE(trap != nullptr);
    CHECK(trap->code == TrapCode::BlockSync);
}

namespace
{

/// A component whose root, which cannot block, lowers B's sync export `f` synchronously into its own
/// export `run`. B may block (it lowers an async import it never calls), and records, through its import
/// `seen`, whether `f` runs on a component thread; the root's `run` records the same through `outer`.
constexpr auto NonBlockingCallerOfBlocking = std::string_view { R"((component
  (import "seen" (func $seen))
  (import "outer" (func $outer))
  (import "unused" (func $unused async))
  (component $B
    (import "seen" (func $seen))
    (import "unused" (func $unused async))
    (core func $seen (canon lower (func $seen)))
    (core func $unused (canon lower (func $unused)))
    (core module $m
      (import "" "seen" (func $seen))
      (import "" "unused" (func $unused))
      (func (export "f") (result i32) (call $seen) (i32.const 7)))
    (core instance $i (instantiate $m (with "" (instance (export "seen" (func $seen))
                                                         (export "unused" (func $unused))))))
    (func (export "f") (result u32) (canon lift (core func $i "f"))))
  (instance $b (instantiate $B (with "seen" (func $seen)) (with "unused" (func $unused))))
  (core func $f (canon lower (func $b "f")))
  (core func $outer (canon lower (func $outer)))
  (core module $m
    (import "" "f" (func $f (result i32)))
    (import "" "outer" (func $outer))
    (func (export "run") (result i32) (call $outer) (call $f)))
  (core instance $i (instantiate $m (with "" (instance (export "f" (func $f)) (export "outer" (func $outer))))))
  (func (export "run") (result u32) (canon lift (core func $i "run"))))
)" };

/// Where NonBlockingCallerOfBlocking's code ran.
struct ThreadsSeen
{
    std::optional<bool> callee {}; ///< Whether B's `f` ran on a component thread's fiber.
    std::optional<bool> caller {}; ///< Whether the root's `run` did (an inline call's thread has none).
    uint32_t unusedCalls = 0;      ///< How often its import `unused`, which nothing should call, was called.
};

/// Calls NonBlockingCallerOfBlocking's `run` on @p engine, REQUIREd to return 7 and leave no thread.
[[nodiscard]] ThreadsSeen runNonBlockingCallerOfBlocking(isoline::api::ExecutionEngine engine)
{
    auto seen = ThreadsSeen {};
    auto const recorder = [](std::optional<bool>& slot) {
        return hostFunction([&slot](ComponentStore& store,
                                    Values const&,
                                    ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> {
            slot = store.scheduler().currentThread() != nullptr;
            return {};
        });
    };
    auto const never = hostFunction([&seen](ComponentStore&,
                                            Values const&,
                                            ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> {
        ++seen.unusedCalls;
        return {};
    });
    auto harness = asyncHarness(NonBlockingCallerOfBlocking, engine);
    auto const instance =
        harness.instance(importsOf({ recorder(seen.callee), recorder(seen.caller), never }));
    CHECK(u32Result(call(*harness.store, instance, "run")) == 7);
    CHECK(harness.store->scheduler().liveThreads() == 0);
    CHECK(seen.unusedCalls == 0);
    return seen;
}

} // namespace

TEST_CASE("AsyncCalls.nonBlockingCallerReachesBlockingCallee")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(runNonBlockingCallerOfBlocking(engine).callee == true);
}

TEST_CASE("CanBlock.syncCallerOfBlockingCalleeNeedsNoFiber")
{
    // Top-level Review Focus 3: the caller, which cannot block, runs on the host's stack; only the callee,
    // which may, runs on a fiber; and the result is right.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const seen = runNonBlockingCallerOfBlocking(engine);
    CHECK(seen.caller == false);
    CHECK(seen.callee == true);
}

TEST_CASE("AsyncCalls.forceFibersRunsSyncSuite")
{
    // guestToGuest()'s calls give the same outcomes when every call runs on a fiber.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const bytes = guestToGuest();
    using Outcome = std::optional<TrapCode>;
    auto const outcomes = [&](FiberPolicy fibers) {
        auto results = std::vector<Outcome> {};
        for (auto const* name: { "run-take", "run-give", "run-str" })
        {
            auto harness =
                Harness { bytes, HarnessOptions { .engine = engine, .concurrency = concurrencyOf(fibers) } };
            auto const resource = std::make_shared<isoline::component::runtime::HostResourceIdentity const>(
                isoline::component::runtime::HostResourceIdentity { .name = "r" });
            auto imports = isoline::component::runtime::ResolvedImports {};
            imports.values.emplace_back(
                isoline::component::runtime::HostResourceImport { .identity = resource });
            auto next = uint64_t { 1 };
            imports.values.emplace_back(
                hostFunction([&](ComponentStore& store,
                                 Values const&,
                                 ValueBuilder& results) -> std::expected<void, isoline::api::HostFailure> {
                    auto const type = store.hostResourceTypeOf(*resource);
                    if (!type)
                        return std::unexpected { embedderFailure() };
                    results.resource(
                        isoline::component::canonical::ResourceValue { .type = *type, .rep = next++ });
                    return {};
                }));
            imports.imports = { 0, 1 };
            auto const instance = harness.instance(imports);
            auto const outcome = call(*harness.store, instance, name);
            results.push_back(outcome.result ? Outcome {} : Outcome { trapCodeOf(outcome) });
            CHECK(harness.store->scheduler().liveThreads() == 0);
        }
        return results;
    };
    auto const statically = outcomes(FiberPolicy::Static);
    CHECK(statically == outcomes(FiberPolicy::Always));
    // run-str's `realloc` traps; the others succeed.
    CHECK(statically == std::vector<Outcome> { std::nullopt, std::nullopt, TrapCode::Core });
}

TEST_CASE("AsyncCalls.unwoundCallerNeverResolved")
{
    // Review Focus B1: f blocks in its sync lower of g, whose stack Subtask is g's caller. A second thread of
    // g's task, started in g's call and waiting for what never comes, outlives f in the unwind at the
    // lockdown (D13), which unwinds threads in the order they were made: f's frames end first, and once they
    // did, g's task has no caller left to resolve into.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const never = isoline::component::runtime::Subtask {};
    auto callerAttached = std::optional<bool> {};
    auto setNewAndSpawn = hostFunction([&](ComponentStore& store, Values const& args, ValueBuilder& results)
                                           -> std::expected<void, isoline::api::HostFailure> {
        auto* const current = store.currentThread();
        if (current == nullptr)
            return std::unexpected { embedderFailure(1) };
        auto made = store.scheduler().createThread(
            current->task(),
            [&never,
             &callerAttached](isoline::component::runtime::Thread& self) -> std::expected<void, CallError> {
                std::ignore =
                    self.waitUntil(isoline::component::runtime::SubtaskResolved { .subtask = &never },
                                   isoline::component::runtime::Cancellable::No);
                callerAttached = self.task().hasCaller();
                return {};
            });
        if (!made || !store.scheduler().resume(made->get()))
            return std::unexpected { embedderFailure(2) };
        return waitableSetNew()->call(store, args, results);
    });
    auto harness = asyncHarness(SyncCallerOfNeverResolving, engine);
    auto const instance = harness.instance(importsOf({ setNewAndSpawn }));
    REQUIRE(trapCodeOf(call(*harness.store, instance, "f")) == TrapCode::BlockSync);
    // The lockdown unwound all three (D13).
    REQUIRE(harness.store->scheduler().liveThreads() == 0);
    harness.store.reset();
    CHECK(callerAttached == false);
}

TEST_CASE("AsyncCalls.threadCapRefusalLeaksNothing")
{
    // Review Focus B3, through a call: a refused implicit thread leaves the live bytes, the task table, the
    // fiber pool and the instance's thread table as they were, and the call fails Threads.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto options = asyncOptions(engine);
    options.limits.maxThreads = 1;
    auto harness = Harness { componentOfText(callbackComponent(
                                 "(i32.or (i32.shl (call $set-new) (i32.const 4)) (i32.const 2))")),
                             options };
    auto& store = *harness.store;
    auto const instance = harness.instance(importsOf({ waitableSetNew() }));
    auto const tasks = store.resources().tasks().size();
    // The only thread the store may hold, kept by a task of the test's.
    auto& holder =
        store.resources().tasks().begin(instance, isoline::component::runtime::TaskExclusivity::Shared);
    auto held = store.scheduler().createThread(
        holder, [](isoline::component::runtime::Thread&) -> std::expected<void, CallError> { return {}; });
    REQUIRE(held.has_value());
    auto const charged = store.liveBytes()->live();
    {
        // Under an entry in progress, as in a host function that swallows the failure: the lockdown releases
        // nothing yet (D13), so what the refusal itself left behind shows.
        auto const outer = ActiveCall { store };
        CHECK(trapCodeOf(call(store, instance, "f")) == TrapCode::Threads);
        CHECK(store.liveBytes()->live() == charged);
        CHECK(store.resources().tasks().size() == tasks + 1);
        CHECK(store.instanceState(instance).threads.size() == 0);
        CHECK(store.scheduler().liveThreads() == 1);
    }
    // The outermost entry releases the held thread, which never ran, and ends its task.
    store.unwindIfLockedDown();
    CHECK(store.resources().tasks().size() == 0);
    CHECK(store.scheduler().liveThreads() == 0);
}

namespace
{

/// A component whose root `run: async func() -> u32`, lifted with a callback, lowers G's `g` asynchronously
/// four times and WAITs on a set of its subtasks; it returns the number of subtask events once four came.
/// Each `g`, lifted with a callback, lowers H's `h` asynchronously and WAITs on a set of its subtask; each
/// `h`, lifted with a callback, YIELDs once and returns. Before it WAITs, `run` calls its import `probe`.
constexpr auto WaitingCallbackTasks = std::string_view { R"((component
  (import "set-new" (func $set-new (result u32)))
  (import "join" (func $join (param "w" u32) (param "s" u32)))
  (import "probe" (func $probe))
  (component $H
    (core func $task.return (canon task.return))
    (core module $m
      (import "" "task.return" (func $task.return))
      (func (export "h") (result i32) (i32.const 1))
      (func (export "cb") (param i32 i32 i32) (result i32) (call $task.return) (i32.const 0)))
    (core instance $i (instantiate $m (with "" (instance (export "task.return" (func $task.return))))))
    (func (export "h") async (canon lift (core func $i "h") async (callback (core func $i "cb")))))
  (component $G
    (import "set-new" (func $set-new (result u32)))
    (import "join" (func $join (param "w" u32) (param "s" u32)))
    (import "h" (func $h async))
    (core func $set-new (canon lower (func $set-new)))
    (core func $join (canon lower (func $join)))
    (core func $h (canon lower (func $h) async))
    (core func $task.return (canon task.return))
    (core module $m
      (import "" "set-new" (func $set-new (result i32)))
      (import "" "join" (func $join (param i32 i32)))
      (import "" "h" (func $h (result i32)))
      (import "" "task.return" (func $task.return))
      (func (export "g") (result i32) (local $set i32)
        (local.set $set (call $set-new))
        (call $join (i32.shr_u (call $h) (i32.const 4)) (local.get $set))
        (i32.or (i32.shl (local.get $set) (i32.const 4)) (i32.const 2)))
      (func (export "cb") (param i32 i32 i32) (result i32) (call $task.return) (i32.const 0)))
    (core instance $i (instantiate $m (with "" (instance (export "set-new" (func $set-new))
                                                         (export "join" (func $join))
                                                         (export "h" (func $h))
                                                         (export "task.return" (func $task.return))))))
    (func (export "g") async (canon lift (core func $i "g") async (callback (core func $i "cb")))))
  (instance $h (instantiate $H))
  (instance $g (instantiate $G (with "set-new" (func $set-new)) (with "join" (func $join)) (with "h" (func $h "h"))))
  (core func $g (canon lower (func $g "g") async))
  (core func $set-new (canon lower (func $set-new)))
  (core func $join (canon lower (func $join)))
  (core func $probe (canon lower (func $probe)))
  (core func $task.return (canon task.return (result u32)))
  (core module $m
    (import "" "g" (func $g (result i32)))
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "join" (func $join (param i32 i32)))
    (import "" "probe" (func $probe))
    (import "" "task.return" (func $task.return (param i32)))
    (global $set (mut i32) (i32.const 0))
    (global $events (mut i32) (i32.const 0))
    (func (export "run") (result i32) (local $calls i32)
      (global.set $set (call $set-new))
      (loop $again
        (call $join (i32.shr_u (call $g) (i32.const 4)) (global.get $set))
        (local.set $calls (i32.add (local.get $calls) (i32.const 1)))
        (br_if $again (i32.lt_u (local.get $calls) (i32.const 4))))
      (call $probe)
      (i32.or (i32.shl (global.get $set) (i32.const 4)) (i32.const 2)))
    (func (export "cb") (param i32 i32 i32) (result i32)
      (global.set $events (i32.add (global.get $events) (i32.const 1)))
      (if (result i32) (i32.eq (global.get $events) (i32.const 4))
        (then (call $task.return (global.get $events)) (i32.const 0))
        (else (i32.or (i32.shl (global.get $set) (i32.const 4)) (i32.const 2))))))
  (core instance $i (instantiate $m (with "" (instance (export "g" (func $g))
                                                       (export "set-new" (func $set-new))
                                                       (export "join" (func $join))
                                                       (export "probe" (func $probe))
                                                       (export "task.return" (func $task.return))))))
  (func (export "run") async (result u32) (canon lift (core func $i "run") async (callback (core func $i "cb")))))
)" };

/// A component whose root `f`, lifted with a callback, lowers G's `g` asynchronously and YIELDs; its
/// callback returns 0. G's `g`, lifted with a callback, calls `task.return` and YIELDs, and its callback
/// calls `task.return` again.
constexpr auto ReturnsAgainFromCallback = std::string_view { R"((component
  (component $G
    (core func $task.return (canon task.return))
    (core module $m
      (import "" "task.return" (func $task.return))
      (func (export "g") (result i32) (call $task.return) (i32.const 1))
      (func (export "cb") (param i32 i32 i32) (result i32) (call $task.return) (i32.const 0)))
    (core instance $i (instantiate $m (with "" (instance (export "task.return" (func $task.return))))))
    (func (export "g") async (canon lift (core func $i "g") async (callback (core func $i "cb")))))
  (instance $g (instantiate $G))
  (core func $g (canon lower (func $g "g") async))
  (core func $task.return (canon task.return (result u32)))
  (core module $m
    (import "" "g" (func $g (result i32)))
    (import "" "task.return" (func $task.return (param i32)))
    (func (export "f") (result i32) (drop (call $g)) (i32.const 1))
    (func (export "cb") (param i32 i32 i32) (result i32) (call $task.return (i32.const 0)) (i32.const 0)))
  (core instance $i (instantiate $m (with "" (instance (export "g" (func $g))
                                                       (export "task.return" (func $task.return))))))
  (func (export "f") async (result u32) (canon lift (core func $i "f") async (callback (core func $i "cb")))))
)" };

/// A component nesting A and B: A's `f`, lifted with a callback, lowers B's sync-lifted `g` synchronously
/// and EXITs; `g` calls B's `task.return` with 7 and returns 7.
constexpr auto SyncCalleeCallsTaskReturn = std::string_view { R"((component
  (component $B
    (core func $task.return (canon task.return (result u32)))
    (core module $m
      (import "" "task.return" (func $task.return (param i32)))
      (func (export "g") (result i32) (call $task.return (i32.const 7)) (i32.const 7)))
    (core instance $i (instantiate $m (with "" (instance (export "task.return" (func $task.return))))))
    (func (export "g") (result u32) (canon lift (core func $i "g"))))
  (component $A
    (import "g" (func $g (result u32)))
    (core func $g (canon lower (func $g)))
    (core module $m
      (import "" "g" (func $g (result i32)))
      (func (export "f") (result i32) (drop (call $g)) (i32.const 0))
      (func (export "cb") (param i32 i32 i32) (result i32) unreachable))
    (core instance $i (instantiate $m (with "" (instance (export "g" (func $g))))))
    (func (export "f") async (result u32) (canon lift (core func $i "f") async (callback (core func $i "cb")))))
  (instance $b (instantiate $B))
  (instance $a (instantiate $A (with "g" (func $b "g"))))
  (func (export "f") (alias export $a "f")))
)" };

/// A component whose sync `a` returns what its host import `reach` returns; `b`, its nested B's, is
/// async-typed and stackful, yields once (so its call is unresolved when its lift returns) and returns 7.
constexpr auto InlineCallerOfHost = std::string_view { R"((component
  (import "reach" (func $reach (result u32)))
  (component $B
    (core func $task.return (canon task.return (result u32)))
    (core func $yield (canon thread.yield))
    (core module $m
      (import "" "task.return" (func $task.return (param i32)))
      (import "" "yield" (func $yield (result i32)))
      (func (export "b") (drop (call $yield)) (call $task.return (i32.const 7))))
    (core instance $i (instantiate $m (with "" (instance
      (export "task.return" (func $task.return)) (export "yield" (func $yield))))))
    (func (export "b") async (result u32) (canon lift (core func $i "b") async)))
  (instance $b (instantiate $B))
  (core func $reach (canon lower (func $reach)))
  (core module $m
    (import "" "reach" (func $reach (result i32)))
    (func (export "a") (result i32) (call $reach)))
  (core instance $i (instantiate $m (with "" (instance (export "reach" (func $reach))))))
  (func (export "a") (result u32) (canon lift (core func $i "a")))
  (func (export "b") (alias export $b "b")))
)" };

/// A component whose async-typed `f`, lifted stackful, so on a fiber, lowers B's sync `b` synchronously; `b`
/// runs inline (B cannot block), its seatless thread innermost, and calls the host's `reach`. C's `w`, lifted
/// with a callback, WAITs on a set of its own that no event ever reaches.
constexpr auto FiberInlineCallerOfHost = std::string_view { R"((component
  (import "reach" (func $reach (result u32)))
  (import "set-new" (func $set-new (result u32)))
  (component $B
    (import "reach" (func $reach (result u32)))
    (core func $reach (canon lower (func $reach)))
    (core module $m
      (import "" "reach" (func $reach (result i32)))
      (func (export "b") (result i32) (call $reach)))
    (core instance $i (instantiate $m (with "" (instance (export "reach" (func $reach))))))
    (func (export "b") (result u32) (canon lift (core func $i "b"))))
  (instance $b (instantiate $B (with "reach" (func $reach))))
  (component $C
    (import "set-new" (func $set-new (result u32)))
    (core func $set-new (canon lower (func $set-new)))
    (core module $m
      (import "" "set-new" (func $set-new (result i32)))
      (func (export "w") (result i32) (i32.or (i32.shl (call $set-new) (i32.const 4)) (i32.const 2)))
      (func (export "cb") (param i32 i32 i32) (result i32) unreachable))
    (core instance $i (instantiate $m (with "" (instance (export "set-new" (func $set-new))))))
    (func (export "w") async (result u32) (canon lift (core func $i "w") async (callback (core func $i "cb")))))
  (instance $c (instantiate $C (with "set-new" (func $set-new))))
  (core func $b (canon lower (func $b "b")))
  (core func $task.return (canon task.return (result u32)))
  (core module $m
    (import "" "b" (func $b (result i32)))
    (import "" "task.return" (func $task.return (param i32)))
    (func (export "f") (call $task.return (call $b))))
  (core instance $i (instantiate $m (with "" (instance
    (export "b" (func $b)) (export "task.return" (func $task.return))))))
  (func (export "f") async (result u32) (canon lift (core func $i "f") async))
  (func (export "w") (alias export $c "w")))
)" };

/// A component whose `f`, lifted with a callback, makes an own of its resource `r` and drops it, then EXITs;
/// `r`'s destructor calls `task.return` with 7, in `f`'s result type and options.
constexpr auto DestructorCallsTaskReturn = std::string_view { R"((component
  (core func $task.return (canon task.return (result u32)))
  (core module $d
    (import "" "task.return" (func $task.return (param i32)))
    (func (export "dtor") (param i32) (call $task.return (i32.const 7))))
  (core instance $d (instantiate $d (with "" (instance (export "task.return" (func $task.return))))))
  (type $r (resource (rep i32) (dtor (core func $d "dtor"))))
  (core func $new (canon resource.new $r))
  (core func $drop (canon resource.drop $r))
  (core module $m
    (import "" "new" (func $new (param i32) (result i32)))
    (import "" "drop" (func $drop (param i32)))
    (func (export "f") (result i32) (call $drop (call $new (i32.const 1))) (i32.const 0))
    (func (export "cb") (param i32 i32 i32) (result i32) unreachable))
  (core instance $i (instantiate $m (with "" (instance (export "new" (func $new)) (export "drop" (func $drop))))))
  (func (export "f") async (result u32) (canon lift (core func $i "f") async (callback (core func $i "cb")))))
)" };

} // namespace

TEST_CASE("AsyncCalls.waitingCallbackTasksHoldNoStack")
{
    // Reconciliation item 14 (D1): a callback-lifted task takes a worker fiber from the store's pool for each
    // core call and gives it back at WAIT, YIELD and EXIT. Four `g` waiting and four `h` yielded beside the
    // running `run` are nine threads, while the fiber budget holds four stacks: those parked hold none, and
    // all of them complete once their events come.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto options = asyncOptions(engine);
    options.limits.maxFiberStackBytes = 4 * options.limits.fiberHostReserveBytes;
    auto harness = Harness { componentOfText(WaitingCallbackTasks), options };
    auto threadsAtProbe = std::optional<std::size_t> {};
    auto probe = hostFunction([&](ComponentStore& store,
                                  Values const&,
                                  ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> {
        threadsAtProbe = store.scheduler().liveThreads();
        return {};
    });
    auto const instance = harness.instance(importsOf({ waitableSetNew(), waitableJoin(), probe }));
    auto const outcome = call(*harness.store, instance, "run");
    // The trap a failed call ended in, by its code; 0 for none.
    CAPTURE(outcome.result.has_value() ? 0U : static_cast<unsigned>(trapCodeOf(outcome)));
    CHECK(u32Result(outcome) == 4);
    CHECK(threadsAtProbe == 9);
    CHECK(harness.store->scheduler().liveThreads() == 0);
}

TEST_CASE("AsyncCalls.taskReturnInSyncCalleeTraps")
{
    // definitions.py's canon_task_return asks the current task, the innermost call's: `g` is sync-lifted,
    // so its `task.return` traps, whether it runs on its caller's stack (Static) or on a thread of its own
    // (Always), and never resolves `f`'s task with `g`'s value.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const fibers = GENERATE(FiberPolicy::Static, FiberPolicy::Always);
    auto harness = asyncHarness(SyncCalleeCallsTaskReturn, engine, fibers);
    CHECK(trapCodeOf(call(*harness.store, harness.instance(), "f")) == TrapCode::TaskSynchronous);
}

TEST_CASE("AsyncCalls.taskReturnInDestructorTraps")
{
    // definitions.py's canon_resource_drop lifts the destructor synchronously, so a `task.return` in it
    // finds a synchronous task and traps (Wasmtime 51 enters a sync call around it): it never resolves
    // `f`'s task, the one whose core call dropped the own.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const fibers = GENERATE(FiberPolicy::Static, FiberPolicy::Always);
    auto harness = asyncHarness(DestructorCallsTaskReturn, engine, fibers);
    CHECK(trapCodeOf(call(*harness.store, harness.instance(), "f")) == TrapCode::TaskSynchronous);
}

TEST_CASE("AsyncCalls.taskReturnAgainFromLaterCallbackTraps")
{
    // g returned at once, so its lower kept no subtask and its caller let it go: its second task.return, from
    // its callback, finds it resolved (D15), not callerless.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(ReturnsAgainFromCallback, engine);
    CHECK(trapCodeOf(call(*harness.store, harness.instance(), "f")) == TrapCode::TaskResolved);
}

TEST_CASE("AsyncCalls.asyncLowerRefusalReleasesSubtask")
{
    // The lower's subtask is charged to the live bytes when it is made; a callee refused its thread leaves
    // it charged no longer.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto options = asyncOptions(engine);
    options.limits.maxThreads = 1;
    auto harness = Harness { componentOfText(ReturnsAgainFromCallback), options };
    auto const instance = harness.instance();
    auto const charged = harness.store->liveBytes()->live();
    // Under an entry in progress, so the lockdown's release (D13) does not give the bytes back instead.
    auto const outer = ActiveCall { *harness.store };
    CHECK(trapCodeOf(call(*harness.store, instance, "f")) == TrapCode::Threads);
    CHECK(harness.store->liveBytes()->live() == charged);
}

TEST_CASE("AsyncCalls.failedCallDetachesItsTask")
{
    // f's call fails BlockSync while f's thread lives on, blocked in its lower: the waiting caller's frames
    // are gone, and f's task names it no more.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(SyncCallerOfNeverResolving, engine);
    auto const instance = harness.instance(importsOf({ waitableSetNew() }));
    auto& tasks = harness.store->resources().tasks();
    // Task ids are serial: f's is the next after this one.
    auto const before = tasks.begin(instance, isoline::component::runtime::TaskExclusivity::Shared).id();
    tasks.end(before);
    {
        // Under an entry in progress, so the lockdown does not yet unwind f's thread and end its task (D13).
        auto const outer = ActiveCall { *harness.store };
        REQUIRE(trapCodeOf(call(*harness.store, instance, "f")) == TrapCode::BlockSync);
        auto const* f = tasks.find(isoline::component::runtime::TaskId { before.value + 1 });
        REQUIRE(f != nullptr);
        CHECK_FALSE(f->hasCaller());
    }
    harness.store->unwindIfLockedDown();
    CHECK(tasks.size() == 0);
}

namespace
{

/// A component whose `run: async func() -> u32`, lifted stackful, calls its import `reach` and returns 1. It
/// re-exports a nested B's sync-lifted `get: func() -> u32`, which calls B's `task.return` with 7 (the result
/// type and options of `run`'s) and returns 7.
constexpr auto AsyncCallerOfDirectTaskReturn = std::string_view { R"((component
  (import "reach" (func $reach))
  (component $B
    (core func $task.return (canon task.return (result u32)))
    (core module $m
      (import "" "task.return" (func $task.return (param i32)))
      (func (export "get") (result i32) (call $task.return (i32.const 7)) (i32.const 7)))
    (core instance $i (instantiate $m (with "" (instance (export "task.return" (func $task.return))))))
    (func (export "get") (result u32) (canon lift (core func $i "get"))))
  (instance $b (instantiate $B))
  (core func $reach (canon lower (func $reach)))
  (core func $task.return (canon task.return (result u32)))
  (core module $m
    (import "" "reach" (func $reach))
    (import "" "task.return" (func $task.return (param i32)))
    (func (export "run") (call $reach) (call $task.return (i32.const 1))))
  (core instance $i (instantiate $m (with "" (instance (export "reach" (func $reach))
                                                       (export "task.return" (func $task.return))))))
  (func (export "run") async (result u32) (canon lift (core func $i "run") async))
  (func (export "get") (alias export $b "get")))
)" };

/// A component whose `f`, lifted with a callback, makes an own of its resource `r` and drops it, then EXITs;
/// `r`'s destructor lowers a nested G's `g` synchronously, which callback-WAITs on a set of its own that no
/// event ever reaches.
constexpr auto DestructorBlocks = std::string_view { R"((component
  (import "set-new" (func $set-new (result u32)))
  (component $G
    (import "set-new" (func $set-new (result u32)))
    (core func $set-new (canon lower (func $set-new)))
    (core module $m
      (import "" "set-new" (func $set-new (result i32)))
      (func (export "g") (result i32) (i32.or (i32.shl (call $set-new) (i32.const 4)) (i32.const 2)))
      (func (export "cb") (param i32 i32 i32) (result i32) unreachable))
    (core instance $i (instantiate $m (with "" (instance (export "set-new" (func $set-new))))))
    (func (export "g") async (result u32) (canon lift (core func $i "g") async (callback (core func $i "cb")))))
  (instance $g (instantiate $G (with "set-new" (func $set-new))))
  (core func $g (canon lower (func $g "g")))
  (core module $d
    (import "" "g" (func $g (result i32)))
    (func (export "dtor") (param i32) (drop (call $g))))
  (core instance $d (instantiate $d (with "" (instance (export "g" (func $g))))))
  (type $r (resource (rep i32) (dtor (core func $d "dtor"))))
  (core func $new (canon resource.new $r))
  (core func $drop (canon resource.drop $r))
  (core module $m
    (import "" "new" (func $new (param i32) (result i32)))
    (import "" "drop" (func $drop (param i32)))
    (func (export "f") (result i32) (call $drop (call $new (i32.const 1))) (i32.const 0))
    (func (export "cb") (param i32 i32 i32) (result i32) unreachable))
  (core instance $i (instantiate $m (with "" (instance (export "new" (func $new)) (export "drop" (func $drop))))))
  (func (export "f") async (result u32) (canon lift (core func $i "f") async (callback (core func $i "cb")))))
)" };

/// A component exporting `f: async func() -> u32`, lifted stackful: it calls `task.return` with 7. Its import
/// `set-new` is callbackComponent()'s, unused.
constexpr auto StackfulReturnsSeven = std::string_view { R"((component
  (import "set-new" (func (result u32)))
  (core func $task.return (canon task.return (result u32)))
  (core module $m
    (import "" "task.return" (func $task.return (param i32)))
    (func (export "f") (call $task.return (i32.const 7))))
  (core instance $i (instantiate $m (with "" (instance (export "task.return" (func $task.return))))))
  (func (export "f") async (result u32) (canon lift (core func $i "f") async)))
)" };

/// A component exporting `f: async func() -> u32`, lifted stackful: it waits forever on an empty waitable set
/// of its own, holding its stack. Its import `set-new` is callbackComponent()'s, unused.
constexpr auto StackfulWaitsForever = std::string_view { R"((component
  (import "set-new" (func (result u32)))
  (core module $libc (memory (export "mem") 1))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (core func $set-new (canon waitable-set.new))
  (core func $wait (canon waitable-set.wait (memory $mem)))
  (core module $m
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "wait" (func $wait (param i32 i32) (result i32)))
    (func (export "f") (drop (call $wait (call $set-new) (i32.const 0)))))
  (core instance $i (instantiate $m (with "" (instance (export "set-new" (func $set-new))
                                                       (export "wait" (func $wait))))))
  (func (export "f") async (result u32) (canon lift (core func $i "f") async)))
)" };

/// A callback's body that calls `task.return` with the event it was called with, packed as `code << 8 | p1
/// << 4 | p2`, and EXITs.
constexpr auto ReturnTheEvent =
    std::string_view { "(call $task.return (i32.or (i32.shl (local.get $code) (i32.const 8))"
                       " (i32.or (i32.shl (local.get $p1) (i32.const 4)) (local.get $p2)))) (i32.const 0)" };

/// How a RecordingCaller's call was resolved.
enum class Resolution : uint8_t
{
    None,      ///< Not yet.
    Returned,  ///< With results.
    Cancelled, ///< Without: the callee was cancelled.
};

/// A caller of a function `func() -> u32` that records how its call was resolved: unlike a lower's, it takes
/// a cancellation too, which only Task 5's built-ins reach through a lower.
class RecordingCaller final: public isoline::component::runtime::ITaskCaller
{
  public:
    /// @param store The store; outlives it.
    /// @param function The function called; outlives it.
    RecordingCaller(ComponentStore& store,
                    isoline::component::runtime::LiftedFunction const& function) noexcept:
        _store { &store }, _function { &function }
    {
    }

    void callBegun(isoline::component::runtime::CancelHandle /*handle*/) noexcept override {}

    [[nodiscard]] std::expected<isoline::component::runtime::PassedValues, CallError> start() override
    {
        auto builder = ValueBuilder { *_function->side.arena,
                                      std::span<isoline::component::types::TypeId const> {},
                                      _store->liveBytes() };
        auto built = builder.finish();
        if (!built)
            return std::unexpected { CallError { embedderFailure() } };
        return isoline::component::runtime::PassedValues::withoutOwns(std::move(*built));
    }

    [[nodiscard]] std::expected<void, CallError> resolve(
        std::optional<isoline::component::runtime::PassedValues> results) override
    {
        if (refusesResolution)
            return std::unexpected { CallError { embedderFailure(RefusedResolution) } };
        if (!results)
        {
            resolution = Resolution::Cancelled;
            return {};
        }
        resolution = Resolution::Returned;
        value = results->values().root(0).scalar<uint32_t>();
        return {};
    }

    /// The code of the failure a refused resolution reports.
    static constexpr auto RefusedResolution = uint32_t { 41 };

    Resolution resolution = Resolution::None; ///< How the call was resolved.
    std::optional<uint32_t> value {};         ///< What it returned, once it did.
    bool refusesResolution = false;           ///< Whether resolve() fails, as a caller without room does.

  private:
    ComponentStore* _store;
    isoline::component::runtime::LiftedFunction const* _function;
};

/// A call of an export of one instance through liftCall() with a RecordingCaller, in one invocation: the
/// test steps between its start and the run that resolves it.
class RecordedCall
{
  public:
    /// Starts the call of @p name of @p instance (REQUIREd to start).
    RecordedCall(ComponentStore& store, uint32_t instance, std::string_view name):
        _store { &store },
        _caller { store, isoline::component::runtime::testing::liftedExport(store, instance, name) },
        _scope { store.coreStore().openInvocation() }
    {
        auto started = isoline::component::runtime::liftCall(
            store, isoline::component::runtime::testing::liftedExport(store, instance, name), _caller);
        REQUIRE(started.has_value());
        _task = std::get<isoline::component::runtime::TaskId>(started->callee);
    }

    /// @return The call's task, while it lives.
    [[nodiscard]] isoline::component::runtime::Task* task() const
    {
        return _store->resources().tasks().find(_task);
    }

    /// Runs the store's threads until the call's task resolved (REQUIREd to).
    void runToResolution()
    {
        auto const ran = _store->scheduler().runUntil(isoline::component::runtime::TaskResolved {
            .tasks = &_store->resources().tasks(), .task = _task });
        REQUIRE(ran.has_value());
        CHECK(*ran == isoline::component::runtime::RunOutcome::Done);
    }

    /// Makes the caller refuse the call's resolution, when it comes.
    void refuseResolution() noexcept { _caller.refusesResolution = true; }

    /// @return The caller, which recorded the resolution.
    [[nodiscard]] RecordingCaller const& caller() const noexcept { return _caller; }

  private:
    ComponentStore* _store;
    RecordingCaller _caller;
    isoline::api::InvocationScope _scope;
    isoline::component::runtime::TaskId _task {};
};

/// A Waitable a test sets events on.
struct TestWaitable: isoline::component::runtime::Waitable
{
    TestWaitable() = default;
};

/// What a callee does with the cancellation of a test.
enum class CancelPlan : uint8_t
{
    None,   ///< None comes.
    Cancel, ///< One is requested while the callee waits.
};

} // namespace

TEST_CASE("AsyncCalls.taskReturnInDirectCallTraps")
{
    // The direct route (D7's typed route, TypedFunction's) of a sync-lifted `get`, reached from a host import
    // of an async `run` on its thread: `get`'s `task.return` finds a synchronous task, its own, and traps
    // (definitions.py's current_task() is the innermost call's), never resolving `run`'s task with 7.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(AsyncCallerOfDirectTaskReturn, engine);
    auto& store = *harness.store;
    auto plan = std::optional<isoline::component::runtime::DirectPlan> {};
    auto direct = std::optional<std::expected<void, CallError>> {};
    auto onThread = std::optional<bool> {};
    auto reach = hostFunction([&](ComponentStore& reached,
                                  Values const&,
                                  ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> {
        onThread = reached.currentThread() != nullptr;
        if (!plan)
            return std::unexpected { embedderFailure() };
        auto results = std::array<isoline::api::Value, 1> {};
        auto none = [](isoline::component::canonical::LiftContext&) -> std::expected<void, CallError> {
            return {};
        };
        direct = isoline::component::runtime::canonLiftDirect(
            reached,
            *plan,
            isoline::component::runtime::DirectValues { .args = {}, .results = results },
            none,
            none);
        return {};
    });
    auto const instance = harness.instance(importsOf({ reach }));
    auto const function = store.function(instance, "get");
    REQUIRE(function.has_value());
    auto const* const get = std::get_if<isoline::component::runtime::LiftedRef>(&*function);
    REQUIRE(get != nullptr);
    auto const& lifted = store.lifted(*get);
    plan = isoline::component::runtime::directPlanOf(
        store,
        *get,
        isoline::component::canonical::flattenFunction(*lifted.side.layouts,
                                                       (*lifted.side.arena)[lifted.type],
                                                       isoline::component::canonical::AbiOptions {},
                                                       isoline::component::canonical::FlattenContext::Lift));
    REQUIRE(plan.has_value());
    std::ignore = call(store, instance, "run");
    CHECK(onThread == true);
    REQUIRE(direct.has_value());
    REQUIRE_FALSE(direct->has_value());
    CHECK(trapCodeOf(direct->error()) == TrapCode::TaskSynchronous);
}

TEST_CASE("AsyncCalls.directCallOnAFiberWithAFullThreadTableTrapsThreads")
{
    // #262 item 2: on a fiber, canonLiftDirect() begins a task and seatless thread of its own in the callee's
    // instance first. With B's thread table full (one thread, held by a task of the test's), it traps Threads
    // before `get` runs, and locks the store down at once, as a trap does.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto options = asyncOptions(engine);
    options.limits.maxThreads = 1;
    auto harness = Harness { componentOfText(AsyncCallerOfDirectTaskReturn), options };
    auto& store = *harness.store;
    auto plan = std::optional<isoline::component::runtime::DirectPlan> {};
    auto direct = std::optional<std::expected<void, CallError>> {};
    auto lockedDown = std::optional<bool> {};
    auto reach = hostFunction([&](ComponentStore& reached,
                                  Values const&,
                                  ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> {
        if (!plan || reached.scheduler().currentThread() == nullptr)
            return std::unexpected { embedderFailure() };
        // The only thread B's table holds.
        auto const held = isoline::component::runtime::TaskInProgress::begin(
            reached.resources().tasks(), reached.scheduler(), *plan->instance());
        if (!held)
            return std::unexpected { embedderFailure(1) };
        auto results = std::array<isoline::api::Value, 1> {};
        auto none = [](isoline::component::canonical::LiftContext&) -> std::expected<void, CallError> {
            return {};
        };
        direct = isoline::component::runtime::canonLiftDirect(
            reached,
            *plan,
            isoline::component::runtime::DirectValues { .args = {}, .results = results },
            none,
            none);
        lockedDown = reached.state() == StoreState::LockedDown;
        return {};
    });
    auto const instance = harness.instance(importsOf({ reach }));
    auto const function = store.function(instance, "get");
    REQUIRE(function.has_value());
    auto const* const get = std::get_if<isoline::component::runtime::LiftedRef>(&*function);
    REQUIRE(get != nullptr);
    auto const& lifted = store.lifted(*get);
    plan = isoline::component::runtime::directPlanOf(
        store,
        *get,
        isoline::component::canonical::flattenFunction(*lifted.side.layouts,
                                                       (*lifted.side.arena)[lifted.type],
                                                       isoline::component::canonical::AbiOptions {},
                                                       isoline::component::canonical::FlattenContext::Lift));
    REQUIRE(plan.has_value());
    std::ignore = call(store, instance, "run");
    REQUIRE(direct.has_value());
    REQUIRE_FALSE(direct->has_value());
    CHECK(trapCodeOf(direct->error()) == TrapCode::Threads);
    CHECK(lockedDown == true);
}

TEST_CASE("AsyncCalls.blockingDestructorTrapsBlockSync")
{
    // A destructor runs inline on its dropper's stack, as definitions.py's canon_resource_drop lifts it
    // synchronously: its sync lower of a call that never resolves cannot block there, on a fiber (Always, and
    // `f` is async) as on the host's stack, and traps BlockSync rather than park the dropper's thread.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const fibers = GENERATE(FiberPolicy::Static, FiberPolicy::Always);
    auto harness = asyncHarness(DestructorBlocks, engine, fibers);
    CHECK(trapCodeOf(callF(harness)) == TrapCode::BlockSync);
    CHECK(harness.store->state() == StoreState::LockedDown);
}

TEST_CASE("AsyncCalls.hostImportOfAnInlineCallRunsAnAsyncCallee")
{
    // Reconciliation item 10 under an inline call: the root's sync `a` runs on the host's stack (the Values
    // route), its seatless thread innermost there, and its host import re-enters the store to call the
    // async-typed `b`. With no fiber to wait on, the scheduler runs `b` to resolution, as it does under the
    // direct route, which keeps no seatless thread, and `a` returns its 7.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(InlineCallerOfHost, engine);
    auto root = std::optional<uint32_t> {};
    auto inner = std::optional<isoline::component::runtime::testing::CallOutcome> {};
    auto onHostStack = std::optional<bool> {};
    auto reach = hostFunction([&](ComponentStore& reached,
                                  Values const&,
                                  ValueBuilder& results) -> std::expected<void, isoline::api::HostFailure> {
        onHostStack = reached.scheduler().currentThread() == nullptr && reached.currentThread() != nullptr;
        if (!root)
            return std::unexpected { embedderFailure(1) };
        inner.emplace(call(reached, *root, "b"));
        if (!inner->result || !inner->values)
            return std::unexpected { embedderFailure(2) };
        results.scalar(inner->values->root(0).scalar<uint32_t>());
        return {};
    });
    root = harness.instance(importsOf({ reach }));
    auto const outcome = call(*harness.store, *root, "a");
    CHECK(onHostStack == true);
    REQUIRE(inner.has_value());
    CAPTURE(inner->result.has_value() ? 0U : static_cast<unsigned>(trapCodeOf(*inner)));
    CHECK(u32Result(*inner) == 7);
    CHECK(u32Result(outcome) == 7);
    CHECK(harness.store->state() != StoreState::LockedDown);
}

TEST_CASE("AsyncCalls.hostImportOfAnInlineCallOnAFiberTrapsBlockSync")
{
    // #262 item 3, the fiber half of reconciliation item 10: `b` runs inline on f's fiber, its seatless
    // thread innermost, and its host import re-enters the store to call C's async-typed `w`, which waits. The
    // seatless thread has no fiber of its own to suspend and refuses to wait (BlockSync); the scheduler does
    // not run from a fiber in its stead.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(FiberInlineCallerOfHost, engine);
    auto root = std::optional<uint32_t> {};
    auto inner = std::optional<isoline::component::runtime::testing::CallOutcome> {};
    auto onFiber = std::optional<bool> {};
    auto reach = hostFunction([&](ComponentStore& reached,
                                  Values const&,
                                  ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> {
        onFiber = reached.scheduler().currentThread() != nullptr && reached.currentThread() != nullptr;
        if (!root)
            return std::unexpected { embedderFailure(1) };
        inner.emplace(call(reached, *root, "w"));
        return std::unexpected { embedderFailure(2) };
    });
    root = harness.instance(importsOf({ reach, waitableSetNew() }));
    std::ignore = call(*harness.store, *root, "f");
    CHECK(onFiber == true);
    REQUIRE(inner.has_value());
    CHECK(trapCodeOf(*inner) == TrapCode::BlockSync);
    CHECK(harness.store->state() == StoreState::LockedDown);
}

TEST_CASE("AsyncCalls.entryWaitsForBackpressure")
{
    // definitions.py's enter_implicit_thread (425-449): an async-typed callee waits for its instance's
    // backpressure to clear, staged with no fiber (#246) or parked with a callback (Stop::Entering), counted
    // as waiting meanwhile. A cancellation requested while it waits resolves it when requested, on the
    // canceller's stack: the task is cancelled, leaves the entry queue, and its core function never runs.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const text = GENERATE(std::string { StackfulReturnsSeven },
                               callbackComponent("(call $task.return (i32.const 7)) (i32.const 0)"));
    auto const plan = GENERATE(CancelPlan::None, CancelPlan::Cancel);
    auto harness = asyncHarness(text, engine);
    auto& store = *harness.store;
    auto const instance = harness.instance(importsOf({ waitableSetNew() }));
    auto& state = store.instanceState(instance);
    state.backpressure = 1;
    auto recorded = RecordedCall { store, instance, "f" };
    CHECK(state.waitingToEnter == 1);
    CHECK(recorded.caller().resolution == Resolution::None);
    // Still behind the backpressure: nothing runs.
    CHECK(store.scheduler().tick() == isoline::component::runtime::TickOutcome::Idle);
    if (plan == CancelPlan::Cancel)
    {
        REQUIRE(recorded.task() != nullptr);
        auto const cancelled = isoline::component::runtime::requestCancellation(
            store, isoline::component::runtime::CancelHandle { .callee = recorded.task()->id() });
        CHECK(cancelled.has_value());
        CHECK(recorded.caller().resolution == Resolution::Cancelled);
        CHECK(recorded.task() == nullptr);
        CHECK(state.waitingToEnter == 0);
        CHECK(store.scheduler().liveThreads() == 0);
        // Once the backpressure clears, nothing is left to run.
        state.backpressure = 0;
        CHECK(store.scheduler().tick() == isoline::component::runtime::TickOutcome::Idle);
        CHECK(recorded.caller().resolution == Resolution::Cancelled);
        return;
    }
    state.backpressure = 0;
    recorded.runToResolution();
    CHECK(state.waitingToEnter == 0);
    CHECK(recorded.caller().resolution == Resolution::Returned);
    CHECK(recorded.caller().value == 7);
    CHECK(store.scheduler().liveThreads() == 0);
}

TEST_CASE("AsyncCalls.stagedStackfulCallsHoldNoStack")
{
    // #246, the stackful twin of waitingCallbackTasksHoldNoStack: a stackful async call that may not enter
    // its instance yet is staged (Wasmtime 51's stage_call()), waiting with no fiber, and takes its stack
    // only once it enters. Eight calls queued behind backpressure in a store whose fiber budget holds two
    // stacks all wait, and once the backpressure clears they enter one per tick, in the order they were made
    // (FIFO, as definitions.py's enter_implicit_thread queues them), each returning its stack as it ends.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto options = asyncOptions(engine);
    options.limits.maxFiberStackBytes = 2 * options.limits.fiberHostReserveBytes;
    auto harness = Harness { componentOfText(StackfulReturnsSeven), options };
    auto& store = *harness.store;
    auto const instance = harness.instance(importsOf({ waitableSetNew() }));
    auto& state = store.instanceState(instance);
    state.backpressure = 1;
    constexpr auto Calls = std::size_t { 8 };
    auto recorded = std::list<RecordedCall> {};
    for ([[maybe_unused]] auto const made: std::views::iota(std::size_t { 0 }, Calls))
        recorded.emplace_back(store, instance, "f");
    CHECK(state.waitingToEnter == Calls);
    CHECK(store.scheduler().liveThreads() == Calls);
    CHECK(store.scheduler().tick() == isoline::component::runtime::TickOutcome::Idle);
    state.backpressure = 0;
    for (auto const entered: std::views::iota(std::size_t { 1 }, Calls + 1))
    {
        CHECK(store.scheduler().tick() == isoline::component::runtime::TickOutcome::Ran);
        // The first `entered` calls returned, in the order they were made; the rest still wait.
        for (auto const& [index, call]: core::views::enumerate(recorded))
        {
            CAPTURE(entered, index);
            CHECK(call.caller().resolution == (index < entered ? Resolution::Returned : Resolution::None));
        }
    }
    CHECK(state.waitingToEnter == 0);
    CHECK(store.scheduler().liveThreads() == 0);
}

TEST_CASE("AsyncCalls.cancelledStagedCallTakesNoStack")
{
    // #246: a staged call (stackful, or parked with a callback) cancelled before it entered is cancelled on
    // its canceller's stack and never takes one: with the only stack of the fiber budget held, the
    // cancellation still resolves it, and it leaves the instance's entry queue.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const text = GENERATE(std::string { StackfulReturnsSeven },
                               callbackComponent("(call $task.return (i32.const 7)) (i32.const 0)"));
    auto options = asyncOptions(engine);
    options.limits.maxFiberStackBytes = options.limits.fiberHostReserveBytes;
    auto harness = Harness { componentOfText(text), options };
    auto& store = *harness.store;
    auto const instance = harness.instance(importsOf({ waitableSetNew() }));
    auto& state = store.instanceState(instance);
    state.backpressure = 1;
    {
        auto first = RecordedCall { store, instance, "f" };
        auto second = RecordedCall { store, instance, "f" };
        CHECK(state.waitingToEnter == 2);
        // A thread that holds the budget's one stack, and never runs.
        auto& holder =
            store.resources().tasks().begin(instance, isoline::component::runtime::TaskExclusivity::Shared);
        auto held = store.scheduler().createThread(
            holder,
            [](isoline::component::runtime::Thread&) -> std::expected<void, CallError> { return {}; });
        REQUIRE(held.has_value());
        REQUIRE(first.task() != nullptr);
        auto const cancelled = isoline::component::runtime::requestCancellation(
            store, isoline::component::runtime::CancelHandle { .callee = first.task()->id() });
        CAPTURE(cancelled.has_value() ? 0U : static_cast<unsigned>(trapCodeOf(cancelled.error())));
        CHECK(cancelled.has_value());
        CHECK(first.caller().resolution == Resolution::Cancelled);
        CHECK(first.task() == nullptr);
        CHECK(state.waitingToEnter == 1);
        CHECK(second.caller().resolution == Resolution::None);
        CHECK(store.scheduler().liveThreads() == 2);
    }
    // The holder and the second call never ran; the store's teardown releases them.
    harness.store.reset();
}

TEST_CASE("AsyncCalls.callBehindReadyStagedCallsWaits")
{
    // definitions.py's enter_implicit_thread (425-439): a call waits to enter while others already wait, even
    // once the backpressure cleared. Made after the backpressure cleared but before the tick that starts the
    // call ahead of it, it is staged behind that one (stackful, or parked with a callback) instead of
    // jumping the queue, and enters only after it.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const text = GENERATE(std::string { StackfulReturnsSeven },
                               callbackComponent("(call $task.return (i32.const 7)) (i32.const 0)"));
    auto harness = asyncHarness(text, engine);
    auto& store = *harness.store;
    auto const instance = harness.instance(importsOf({ waitableSetNew() }));
    auto& state = store.instanceState(instance);
    state.backpressure = 1;
    auto first = RecordedCall { store, instance, "f" };
    state.backpressure = 0;
    CHECK(state.waitingToEnter == 1);
    auto second = RecordedCall { store, instance, "f" };
    CHECK(second.caller().resolution == Resolution::None);
    CHECK(state.waitingToEnter == 2);
    CHECK(store.scheduler().tick() == isoline::component::runtime::TickOutcome::Ran);
    CHECK(first.caller().resolution == Resolution::Returned);
    CHECK(second.caller().resolution == Resolution::None);
    CHECK(state.waitingToEnter == 1);
    CHECK(store.scheduler().tick() == isoline::component::runtime::TickOutcome::Ran);
    CHECK(second.caller().resolution == Resolution::Returned);
    CHECK(second.caller().value == 7);
    CHECK(state.waitingToEnter == 0);
    CHECK(store.scheduler().liveThreads() == 0);
}

TEST_CASE("AsyncCalls.cancelOfAReadyStagedCallBeforeItStarts")
{
    // #246: a cancellation requested after the backpressure cleared, while the call waits for the tick that
    // would start it (ready, still with no fiber), resolves it at once as cancelled: no tick ever starts it,
    // and the call behind it enters next.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const text = GENERATE(std::string { StackfulReturnsSeven },
                               callbackComponent("(call $task.return (i32.const 7)) (i32.const 0)"));
    auto harness = asyncHarness(text, engine);
    auto& store = *harness.store;
    auto const instance = harness.instance(importsOf({ waitableSetNew() }));
    auto& state = store.instanceState(instance);
    state.backpressure = 1;
    auto first = RecordedCall { store, instance, "f" };
    auto second = RecordedCall { store, instance, "f" };
    state.backpressure = 0;
    REQUIRE(first.task() != nullptr);
    auto const cancelled = isoline::component::runtime::requestCancellation(
        store, isoline::component::runtime::CancelHandle { .callee = first.task()->id() });
    CHECK(cancelled.has_value());
    CHECK(first.caller().resolution == Resolution::Cancelled);
    CHECK(first.task() == nullptr);
    CHECK(state.waitingToEnter == 1);
    CHECK(store.scheduler().liveThreads() == 1);
    CHECK(store.scheduler().tick() == isoline::component::runtime::TickOutcome::Ran);
    CHECK(first.caller().resolution == Resolution::Cancelled);
    CHECK(second.caller().resolution == Resolution::Returned);
    CHECK(store.scheduler().tick() == isoline::component::runtime::TickOutcome::Idle);
    CHECK(state.waitingToEnter == 0);
    CHECK(store.scheduler().liveThreads() == 0);
}

TEST_CASE("AsyncCalls.stagedCallRefusedAStackTrapsWhereItStarts")
{
    // #246: a staged call takes its stack only when a tick starts it, so a fiber budget spent meanwhile
    // refuses it there: two stackful calls block holding the budget's two stacks, and a third, staged behind
    // backpressure, becomes ready. The tick that starts it (here, the loop of an embedder's call, itself
    // staged behind it) traps FiberStackBytes, not the call that staged it; the store locks down, and every
    // call waiting to enter is released with it.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto options = asyncOptions(engine);
    options.limits.maxFiberStackBytes = 2 * options.limits.fiberHostReserveBytes;
    auto harness = Harness { componentOfText(StackfulWaitsForever), options };
    auto& store = *harness.store;
    auto const instance = harness.instance(importsOf({ waitableSetNew() }));
    auto& state = store.instanceState(instance);
    {
        auto blocked = std::list<RecordedCall> {};
        blocked.emplace_back(store, instance, "f");
        blocked.emplace_back(store, instance, "f");
        CHECK(store.scheduler().liveThreads() == 2);
        state.backpressure = 1;
        auto staged = RecordedCall { store, instance, "f" };
        CHECK(state.waitingToEnter == 1);
        state.backpressure = 0;
        CHECK(trapCodeOf(call(store, instance, "f")) == TrapCode::FiberStackBytes);
        CHECK(store.state() == StoreState::LockedDown);
        CHECK(state.waitingToEnter == 0);
        CHECK(staged.caller().resolution == Resolution::None);
        CHECK(staged.task() == nullptr);
        CHECK(store.scheduler().liveThreads() == 0);
    }
    harness.store.reset();
}

TEST_CASE("AsyncCalls.callbackLoopDeliversPendingCancelAtOnce")
{
    // definitions.py's thread_func (2087-2115): with a cancellation pending when the core function returns,
    // the loop calls the callback with TaskCancelled at once, before it looks at the code's index: WAIT on
    // index 5, where nothing is, never traps.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto cancelMe = hostFunction([](ComponentStore& store,
                                    Values const&,
                                    ValueBuilder& results) -> std::expected<void, isoline::api::HostFailure> {
        auto* const thread = store.currentThread();
        if (thread == nullptr)
            return std::unexpected { embedderFailure() };
        thread->task().markPendingCancel();
        results.scalar(uint32_t { 0 });
        return {};
    });
    auto harness =
        asyncHarness(callbackComponent("(drop (call $set-new)) (i32.const 0x52)", ReturnTheEvent), engine);
    auto const instance = harness.instance(importsOf({ cancelMe }));
    CHECK(u32Result(call(*harness.store, instance, "f"))
          == static_cast<uint32_t>(isoline::component::runtime::EventCode::TaskCancelled) << 8U);
    CHECK(harness.store->scheduler().liveThreads() == 0);
}

TEST_CASE("AsyncCalls.callbackWaitIsWokenByCancel")
{
    // A callback's WAIT is cancellable: a cancellation requested while it waits on a set no event reaches
    // wakes it, and the callback is called with TaskCancelled (resumeAfterWait()).
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(
        callbackComponent("(i32.or (i32.shl (call $set-new) (i32.const 4)) (i32.const 2))", ReturnTheEvent),
        engine);
    auto& store = *harness.store;
    auto const instance = harness.instance(importsOf({ waitableSetNew() }));
    auto recorded = RecordedCall { store, instance, "f" };
    CHECK(store.scheduler().tick() == isoline::component::runtime::TickOutcome::Idle);
    REQUIRE(recorded.task() != nullptr);
    recorded.task()->markPendingCancel();
    // Asked for again, it is the one cancellation still.
    CHECK(isoline::component::runtime::requestCancellation(
              store, isoline::component::runtime::CancelHandle { .callee = recorded.task()->id() })
              .has_value());
    CHECK(recorded.task()->state() == isoline::component::runtime::Task::State::PendingCancel);
    recorded.runToResolution();
    CHECK(recorded.caller().resolution == Resolution::Returned);
    CHECK(recorded.caller().value
          == static_cast<uint32_t>(isoline::component::runtime::EventCode::TaskCancelled) << 8U);
    CHECK(store.scheduler().liveThreads() == 0);
}

TEST_CASE("AsyncCalls.callbackWaitWaitsForTheExclusiveLock")
{
    // An event in the set wakes a callback's WAIT only once its instance's exclusive lock is free.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(
        callbackComponent("(i32.or (i32.shl (call $set-new) (i32.const 4)) (i32.const 2))", ReturnTheEvent),
        engine);
    auto& store = *harness.store;
    WaitableSet* set = nullptr;
    auto const instance = harness.instance(importsOf({ waitableSetNew(&set) }));
    auto member = TestWaitable {};
    {
        auto recorded = RecordedCall { store, instance, "f" };
        REQUIRE(set != nullptr);
        member.join(set);
        auto& holder =
            store.resources().tasks().begin(instance, isoline::component::runtime::TaskExclusivity::Shared);
        auto held = store.scheduler().createThread(
            holder,
            [](isoline::component::runtime::Thread&) -> std::expected<void, CallError> { return {}; });
        REQUIRE(held.has_value());
        auto& state = store.instanceState(instance);
        state.exclusiveThread = &held->get();
        member.setPendingEvent([] {
            return isoline::component::runtime::Event {
                .code = isoline::component::runtime::EventCode::Subtask, .p1 = 3, .p2 = 2
            };
        });
        // An event, but the lock is held.
        CHECK(store.scheduler().tick() == isoline::component::runtime::TickOutcome::Idle);
        CHECK(recorded.caller().resolution == Resolution::None);
        state.exclusiveThread = nullptr;
        recorded.runToResolution();
        CHECK(recorded.caller().value == ((1U << 8U) | (3U << 4U) | 2U));
    }
    member.join(nullptr);
    // The holder never ran; the store's teardown releases it.
    harness.store.reset();
}

TEST_CASE("AsyncCalls.aCancellationItsCallerRefusesFailsTheEntry")
{
    // A cancellation requested while the call waits to enter is told to the caller when requested (#246);
    // the caller's failure to take it is the request's, stackful or parked with a callback, and the call's
    // thread is released all the same, never entering.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const text = GENERATE(std::string { StackfulReturnsSeven },
                               callbackComponent("(call $task.return (i32.const 7)) (i32.const 0)"));
    auto harness = asyncHarness(text, engine);
    auto& store = *harness.store;
    auto const instance = harness.instance(importsOf({ waitableSetNew() }));
    auto& state = store.instanceState(instance);
    state.backpressure = 1;
    auto recorded = RecordedCall { store, instance, "f" };
    REQUIRE(recorded.task() != nullptr);
    recorded.refuseResolution();
    auto const cancelled = isoline::component::runtime::requestCancellation(
        store, isoline::component::runtime::CancelHandle { .callee = recorded.task()->id() });
    REQUIRE_FALSE(cancelled.has_value());
    auto const* const failure = std::get_if<isoline::api::HostFailure>(&cancelled.error());
    REQUIRE(failure != nullptr);
    CHECK(failure->code == RecordingCaller::RefusedResolution);
    CHECK(recorded.caller().resolution == Resolution::None);
    CHECK(state.waitingToEnter == 0);
    CHECK(store.scheduler().liveThreads() == 0);
    state.backpressure = 0;
    CHECK(store.scheduler().tick() == isoline::component::runtime::TickOutcome::Idle);
}

TEST_CASE("AsyncCalls.callersCodeEndsTheCall")
{
    // A call's on_start and on_resolve are its caller's code: their failure ends the call, and so does a
    // store they left locked down, though they reported success. The callee lifted synchronously, stackful
    // and with a callback.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    constexpr auto SyncLift = std::string_view { R"((component
  (import "set-new" (func (result u32)))
  (core module $m (func (export "f") (result i32) (i32.const 7)))
  (core instance $i (instantiate $m))
  (func (export "f") async (result u32) (canon lift (core func $i "f")))))" };
    // And one that runs inline, on its caller's stack.
    auto inlined = std::string { SyncLift };
    inlined.erase(inlined.find("async "), std::string_view { "async " }.size());
    auto const text = GENERATE_COPY(std::string { SyncLift },
                                    std::string { inlined },
                                    std::string { StackfulReturnsSeven },
                                    callbackComponent("(call $task.return (i32.const 7)) (i32.const 0)"));
    CAPTURE(text);
    auto harness = asyncHarness(text, engine);
    auto& store = *harness.store;
    auto const instance = harness.instance(importsOf({ waitableSetNew() }));
    auto const& function = isoline::component::runtime::testing::liftedExport(store, instance, "f");
    using isoline::component::runtime::PassedValues;
    auto const noValues = [&] {
        auto built = ValueBuilder { *function.side.arena,
                                    std::span<isoline::component::types::TypeId const> {},
                                    store.liveBytes() }
                         .finish();
        REQUIRE(built.has_value());
        return PassedValues::withoutOwns(std::move(*built));
    };
    auto start = std::function<std::expected<PassedValues, CallError>()> { noValues };
    auto resolve = std::function<std::expected<void, CallError>(PassedValues)> {
        [](PassedValues const&) -> std::expected<void, CallError> { return {}; }
    };
    auto const failure = CallError { embedderFailure(5) };

    SECTION("on_start fails")
    {
        start = [&]() -> std::expected<PassedValues, CallError> {
            return std::unexpected { failure };
        };
        auto const called = isoline::component::runtime::canonLift(store, function, start, resolve);
        REQUIRE_FALSE(called.has_value());
        CHECK(std::get<isoline::api::HostFailure>(called.error()).code == 5);
    }
    SECTION("on_start locks the store down")
    {
        start = [&]() -> std::expected<PassedValues, CallError> {
            store.lockDown();
            return noValues();
        };
        auto const called = isoline::component::runtime::canonLift(store, function, start, resolve);
        REQUIRE_FALSE(called.has_value());
        CHECK(trapCodeOf(called.error()) == TrapCode::CannotEnter);
    }
    SECTION("on_resolve fails")
    {
        resolve = [&](PassedValues const&) -> std::expected<void, CallError> {
            return std::unexpected { failure };
        };
        auto const called = isoline::component::runtime::canonLift(store, function, start, resolve);
        REQUIRE_FALSE(called.has_value());
        CHECK(std::get<isoline::api::HostFailure>(called.error()).code == 5);
    }
    SECTION("on_resolve locks the store down")
    {
        resolve = [&](PassedValues const&) -> std::expected<void, CallError> {
            store.lockDown();
            return {};
        };
        auto const called = isoline::component::runtime::canonLift(store, function, start, resolve);
        REQUIRE_FALSE(called.has_value());
        CHECK(trapCodeOf(called.error()) == TrapCode::CannotEnter);
    }
}

TEST_CASE("AsyncCalls.aLockedDownStoreStartsNoCall")
{
    isoline::fiber::testing::requireFiberBackends();
    auto harness = asyncHarness(StackfulReturnsSeven, isoline::api::ExecutionEngine::Reference);
    auto& store = *harness.store;
    auto const instance = harness.instance(importsOf({ waitableSetNew() }));
    auto const& function = isoline::component::runtime::testing::liftedExport(store, instance, "f");
    auto caller = RecordingCaller { store, function };
    store.lockDown();
    auto const lifted = isoline::component::runtime::liftCall(store, function, caller);
    REQUIRE_FALSE(lifted.has_value());
    CHECK(trapCodeOf(lifted.error()) == TrapCode::CannotEnter);
    auto const hosted =
        isoline::component::runtime::startHostCall(store, nullptr, function.side, function.type, caller);
    REQUIRE_FALSE(hosted.has_value());
    CHECK(trapCodeOf(hosted.error()) == TrapCode::CannotEnter);
    CHECK(caller.resolution == Resolution::None);
}

TEST_CASE("AsyncCalls.aCallbackThatTrapsOnItsCancellationEndsTheCall")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto cancelMe = hostFunction([](ComponentStore& store,
                                    Values const&,
                                    ValueBuilder& results) -> std::expected<void, isoline::api::HostFailure> {
        auto* const thread = store.currentThread();
        if (thread == nullptr)
            return std::unexpected { embedderFailure() };
        thread->task().markPendingCancel();
        results.scalar(uint32_t { 0 });
        return {};
    });
    auto harness = asyncHarness(callbackComponent("(drop (call $set-new)) (i32.const 1)"), engine);
    auto const instance = harness.instance(importsOf({ cancelMe }));
    CHECK(trapCodeOf(call(*harness.store, instance, "f")) == TrapCode::Core);
}

TEST_CASE("AsyncCalls.callbackWaitOnAnotherHandleTraps")
{
    // WAIT's index names a handle of the instance, but no waitable set.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(
        callbackComponent("(i32.or (i32.shl (call $set-new) (i32.const 4)) (i32.const 2))"), engine);
    auto waitableNew = hostFunction([](ComponentStore& store, Values const&, ValueBuilder& results)
                                        -> std::expected<void, isoline::api::HostFailure> {
        auto const instance = currentInstance(store);
        auto waitable = store.waitables().create<TestWaitable>();
        if (!instance || !waitable)
            return std::unexpected { embedderFailure(1) };
        auto index = store.instanceState(*instance).handles.add(WaitableEntry {
            .kind = isoline::component::runtime::WaitableKind::Subtask, .waitable = &waitable->get() });
        if (!index)
            return std::unexpected { embedderFailure(2) };
        results.scalar(*index);
        return {};
    });
    auto const instance = harness.instance(importsOf({ waitableNew }));
    CHECK(trapCodeOf(call(*harness.store, instance, "f")) == TrapCode::WrongHandleType);
}

TEST_CASE("AsyncCalls.aFullThreadTableRefusesTheCall")
{
    // A call takes a thread of its instance's table, inline or on a thread of its own: one the test holds
    // leaves none.
    isoline::fiber::testing::requireFiberBackends();
    auto const asyncness = GENERATE(std::string_view {}, std::string_view { "async" });
    CAPTURE(asyncness);
    auto options = asyncOptions(isoline::api::ExecutionEngine::Reference);
    options.limits.maxThreads = 1;
    auto harness = Harness { componentOfText(std::string { R"((component
  (core func $get (canon context.get i32 0))
  (core module $m
    (import "" "get" (func $get (result i32)))
    (func (export "f") (result i32) (call $get)))
  (core instance $i (instantiate $m (with "" (instance (export "get" (func $get))))))
  (func (export "f") )" } + std::string { asyncness }
                                             + R"( (result u32) (canon lift (core func $i "f")))))"),
                             options };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    {
        auto const held = isoline::component::runtime::TaskInProgress::begin(
            store.resources().tasks(), store.scheduler(), store.instanceState(instance));
        REQUIRE(held.has_value());
        // Under an entry in progress, so that the lockdown's release waits for the test's task.
        auto const outer = ActiveCall { store };
        CHECK(trapCodeOf(call(store, instance, "f")) == TrapCode::Threads);
    }
    CHECK(store.scheduler().liveThreads() == 0);
}

namespace
{
/// A component over the host's `fill: func()` and `now: async func() -> u32`. Its nested G exports `g`, which
/// returns 7 at once, and `y`, which yields first and then returns 8. Its own exports, `async func() -> u32`
/// lifted without `async`, lower them asynchronously: `now` the host's, with its result at 16, and returns
/// the lower's status and that result, packed; `outside` G's `g`, its result past the memory; `filled-g` and
/// `filled-y` call `fill` and then `g` or `y`, and return the lower's status.
constexpr auto AsyncLowers = std::string_view { R"((component
  (import "fill" (func $fill))
  (import "now" (func $now async (result u32)))
  (component $G
    (core func $return (canon task.return (result u32)))
    (core module $m
      (import "" "return" (func $return (param i32)))
      (func (export "g") (result i32) (call $return (i32.const 7)) (i32.const 0))
      (func (export "y") (result i32) (i32.const 1))
      (func (export "cb") (param i32 i32 i32) (result i32) (call $return (i32.const 8)) (i32.const 0)))
    (core instance $i (instantiate $m (with "" (instance (export "return" (func $return))))))
    (func (export "g") async (result u32) (canon lift (core func $i "g") async (callback (core func $i "cb"))))
    (func (export "y") async (result u32) (canon lift (core func $i "y") async (callback (core func $i "cb")))))
  (instance $g (instantiate $G))
  (core module $libc (memory (export "mem") 1))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (core func $fill (canon lower (func $fill)))
  (core func $now (canon lower (func $now) async (memory $mem)))
  (core func $g (canon lower (func $g "g") async (memory $mem)))
  (core func $y (canon lower (func $g "y") async (memory $mem)))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "fill" (func $fill))
    (import "" "now" (func $now (param i32) (result i32)))
    (import "" "g" (func $g (param i32) (result i32)))
    (import "" "y" (func $y (param i32) (result i32)))
    (func (export "now") (result i32)
      (i32.or (i32.shl (call $now (i32.const 16)) (i32.const 8)) (i32.load (i32.const 16))))
    (func (export "outside") (result i32) (call $g (i32.const 65536)))
    (func (export "filled-g") (result i32) (call $fill) (call $g (i32.const 16)))
    (func (export "filled-y") (result i32) (call $fill) (call $y (i32.const 16))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "fill" (func $fill))
    (export "now" (func $now))
    (export "g" (func $g))
    (export "y" (func $y))))))
  (func (export "now") async (result u32) (canon lift (core func $i "now")))
  (func (export "outside") async (result u32) (canon lift (core func $i "outside")))
  (func (export "filled-g") async (result u32) (canon lift (core func $i "filled-g")))
  (func (export "filled-y") async (result u32) (canon lift (core func $i "filled-y")))))" };

/// A host function `func() -> u32` returning 9.
[[nodiscard]] auto nine()
{
    return hostFunction([](ComponentStore&,
                           Values const&,
                           ValueBuilder& results) -> std::expected<void, isoline::api::HostFailure> {
        results.scalar(uint32_t { 9 });
        return {};
    });
}

/// A host function `func()` that does nothing.
[[nodiscard]] auto nothing()
{
    return hostFunction([](ComponentStore&,
                           Values const&,
                           ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> { return {}; });
}
} // namespace

TEST_CASE("AsyncCalls.asyncLowerOfASyncHostFunctionReturnsAtOnce")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(AsyncLowers, engine);
    // The lower's status is RETURNED (2), with no handle; the result is in memory.
    CHECK(u32Result(call(*harness.store, harness.instance(importsOf({ nothing(), nine() })), "now"))
          == ((2U << 8U) | 9U));
}

TEST_CASE("AsyncCalls.asyncLowersResultPastTheMemoryTraps")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(AsyncLowers, engine);
    CHECK(trapCodeOf(call(*harness.store, harness.instance(importsOf({ nothing(), nine() })), "outside"))
          == TrapCode::OutOfBounds);
}

TEST_CASE("AsyncCalls.asyncLowerWithoutRoomForItsSubtaskTraps")
{
    // The subtask is charged before the callee runs; one that did not return at once takes a handle too.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));

    SECTION("the live bytes")
    {
        auto harness = asyncHarness(AsyncLowers, engine);
        auto fill = hostFunction([](ComponentStore& store,
                                    Values const&,
                                    ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> {
            auto& budget = *store.liveBytes();
            if (!budget.charge(budget.available()))
                return std::unexpected { embedderFailure() };
            return {};
        });
        CHECK(trapCodeOf(call(*harness.store, harness.instance(importsOf({ fill, nine() })), "filled-g"))
              == TrapCode::LiveValueBytes);
    }

    SECTION("the handles")
    {
        auto options = asyncOptions(engine);
        options.limits.maxHandles = 4;
        auto harness = Harness { componentOfText(AsyncLowers), options };
        auto fill = hostFunction([](ComponentStore& store,
                                    Values const&,
                                    ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> {
            auto const instance = currentInstance(store);
            auto set = store.waitables().createSet();
            if (!instance || !set)
                return std::unexpected { embedderFailure() };
            // Until the cap refuses one.
            while (store.instanceState(*instance).handles.add(WaitableSetEntry { &set->get() }))
            {
            }
            return {};
        });
        auto const instance = harness.instance(importsOf({ fill, nine() }));
        CHECK(trapCodeOf(call(*harness.store, instance, "filled-y")) == TrapCode::Handles);
    }
}

TEST_CASE("AsyncCalls.returnedEndsLeaveTheArguments")
{
    // The ends a host call's results hand on are the callee's to settle no more; the scan ends with them.
    using isoline::component::canonical::EndValue;
    using isoline::component::types::DefinedType;
    using isoline::component::types::ValueKind;
    auto arena = isoline::component::types::TypeArena { isoline::component::ComponentLimits {} };
    auto const stream = arena.intern(
        DefinedType { .kind = ValueKind::Stream, .children = { arena.primitive(ValueKind::U8) } });
    REQUIRE(stream.has_value());
    auto const roots = std::vector { *stream, *stream, *stream };
    auto builder = ValueBuilder {
        arena, roots, std::make_shared<isoline::component::canonical::LiveBytesBudget>(uint64_t { 1 } << 16U)
    };
    constexpr auto First = EndValue { .slot = 1, .generation = 1 };
    constexpr auto Second = EndValue { .slot = 2, .generation = 1 };
    constexpr auto Own = EndValue { .slot = 3, .generation = 1 };
    builder.endValue(Own).endValue(First).endValue(Second);
    auto const results = builder.finish();
    REQUIRE(results.has_value());

    auto partly = std::vector { First, EndValue { .slot = 4, .generation = 1 } };
    isoline::component::runtime::removeReturnedEnds(partly, *results);
    CHECK(partly == std::vector { EndValue { .slot = 4, .generation = 1 } });
    auto wholly = std::vector { First };
    isoline::component::runtime::removeReturnedEnds(wholly, *results);
    CHECK(wholly.empty());
    auto none = std::vector<EndValue> {};
    isoline::component::runtime::removeReturnedEnds(none, *results);
    CHECK(none.empty());
}

TEST_CASE("AsyncCalls.callbackWaitOnABadIndexTraps")
{
    // WAIT's index names nothing in the instance's table.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = asyncHarness(callbackComponent("(i32.const 0x52)"), engine);
    CHECK(trapCodeOf(callF(harness)) == TrapCode::UnknownHandle);
    CHECK(harness.store->state() == StoreState::LockedDown);
}
