// SPDX-License-Identifier: Apache-2.0
// Fibers' stacks are roots (P20 Task 20): a component thread suspended in a guest call holds frames whose
// references a collection another thread of the store runs must see and update in place; the thread reads its
// heap where it is once it resumes; and a thread that ends without resuming, interrupted or unwound, lets go
// of what its frames held. Each runs on both interpreters, under the stress collector, which collects at
// every safepoint, moves every object and poisons from-space: a reference no root visit updated reads the
// poison. The compiled engine runs them too (P20b Task 26), in both modes where the host runs compiled code:
// its frames on a suspended fiber are walked by their stack maps from the exit frame the wait parked.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/component/binary/testing/Builder.hpp>
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/testing/StressCollector.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>

using isoline::component::binary::CoreSort;
using isoline::component::binary::PrimitiveValueType;
using isoline::component::binary::Sort;
using isoline::component::binary::testing::ComponentBuilder;
using isoline::component::runtime::ActiveCall;
using isoline::component::runtime::CallError;
using isoline::component::runtime::ComponentStore;
using isoline::component::runtime::TaskExclusivity;
using isoline::component::runtime::Thread;
using isoline::component::runtime::TickOutcome;
using isoline::component::runtime::testing::CoreThreads;
using isoline::component::runtime::testing::Engines;
using isoline::component::runtime::testing::Harness;
using isoline::component::runtime::testing::HarnessOptions;

namespace
{

/// What a core call on a component thread came to: its i32 result, or why it failed; none while it runs.
using CoreResult = std::optional<std::expected<uint32_t, isoline::api::CallError>>;

/// A component of one core module with a shared memory, whose waits on its word 0 suspend their fiber, and a
/// GC heap. Its exports, each lifted as a function of no parameters answering a u32:
/// - `hold-one`, `hold-four` make three boxes of the value v (1 or 4), v + 1 and v + 2, keep the first two in
///   locals and the third as an operand, wait, then answer 100 * third + 10 * first + second (312 or 645);
/// - `keep` makes a box of 42 and an array of 1,000 i32s whose last is 7, both only in globals (the first as
///   an anyref), waits, then answers the box's field (cast back) plus the array's last element (49);
/// - `hold-alone` makes one box, keeps it in a local only, and waits;
/// - `churn` allocates 101 boxes and drops them, then answers 0: under the stress collector, 101 collections,
///   an odd number of semispace flips, so that the active half is the other one when it is done;
/// - `notify` wakes every waiter on word 0 and answers how many it woke.
[[nodiscard]] std::vector<std::byte> fiberRootsComponent()
{
    auto builder = ComponentBuilder {};
    auto const module = builder.coreModule(isoline::component::runtime::testing::coreModule(R"((module
      (type $box (struct (field (mut i32))))
      (type $ints (array (mut i32)))
      (memory 1 1 shared)
      (global $kept (mut anyref) (ref.null any))
      (global $list (mut (ref null $ints)) (ref.null $ints))
      (func $wait
        (drop (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const -1))))
      (func $hold (param $value i32) (result i32) (local $first (ref null $box)) (local $second (ref null $box))
        (local.set $first (struct.new $box (local.get $value)))
        (local.set $second (struct.new $box (i32.add (local.get $value) (i32.const 1))))
        (struct.new $box (i32.add (local.get $value) (i32.const 2)))
        (drop (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const -1)))
        (i32.mul (struct.get $box 0) (i32.const 100))
        (i32.mul (struct.get $box 0 (local.get $first)) (i32.const 10))
        (i32.add)
        (struct.get $box 0 (local.get $second))
        (i32.add))
      (func (export "hold1") (result i32) (call $hold (i32.const 1)))
      (func (export "hold4") (result i32) (call $hold (i32.const 4)))
      (func (export "keep") (result i32)
        (global.set $kept (struct.new $box (i32.const 42)))
        (global.set $list (array.new $ints (i32.const 0) (i32.const 1000)))
        (array.set $ints (global.get $list) (i32.const 999) (i32.const 7))
        (call $wait)
        (i32.add (struct.get $box 0 (ref.cast (ref $box) (global.get $kept)))
                 (array.get $ints (global.get $list) (i32.const 999))))
      (func (export "holdAlone") (result i32) (local $only (ref null $box))
        (local.set $only (struct.new $box (i32.const 5)))
        (call $wait)
        (struct.get $box 0 (local.get $only)))
      (func (export "churn") (result i32) (local $left i32)
        (local.set $left (i32.const 101))
        (loop $again
          (drop (struct.new $box (local.get $left)))
          (local.set $left (i32.sub (local.get $left) (i32.const 1)))
          (br_if $again (local.get $left)))
        (local.get $left))
      (func (export "notify") (result i32)
        (memory.atomic.notify (i32.const 0) (i32.const 2)))))"));
    auto const instance = builder.coreInstantiate(module, {});
    auto const resultType =
        isoline::component::runtime::testing::functionType(builder, {}, PrimitiveValueType::U32);
    // Component names are kebab-case; the core module's are its own.
    for (auto const& [name, core]:
         std::to_array<std::pair<char const*, char const*>>({ { "hold-one", "hold1" },
                                                              { "hold-four", "hold4" },
                                                              { "keep", "keep" },
                                                              { "hold-alone", "holdAlone" },
                                                              { "churn", "churn" },
                                                              { "notify", "notify" } }))
        std::ignore = builder.exportItem(
            name,
            Sort::Func,
            builder.canonLift(builder.aliasCoreExport(instance, core, CoreSort::Func), {}, resultType));
    return builder.build();
}

/// One engine the fiber roots are held on, and the mode it runs in: the compiled engine roots the abstract
/// stack in Deterministic mode and the live references alone in Production (P20 D6), so it runs in each.
struct EngineUnderTest
{
    isoline::api::ExecutionEngine engine; ///< The engine.
    isoline::api::ExecutionMode mode;     ///< Its mode.
};

/// Every engine the tests run on: both interpreters, and the compiled engine in each mode where the host runs
/// compiled code (execution::hostRunsCompiledCode()).
/// @return The engines, as GENERATE(from_range(…)) takes them.
[[nodiscard]] std::span<EngineUnderTest const> enginesUnderTest()
{
    static auto const engines = [] {
        auto all = std::vector<EngineUnderTest> {};
        for (auto const engine: Engines)
            all.push_back({ .engine = engine, .mode = isoline::api::ExecutionMode::Production });
        if (isoline::execution::hostRunsCompiledCode())
            for (auto const mode:
                 { isoline::api::ExecutionMode::Production, isoline::api::ExecutionMode::Deterministic })
                all.push_back({ .engine = isoline::api::ExecutionEngine::Compiled, .mode = mode });
        return all;
    }();
    return engines;
}

/// A harness of fiberRootsComponent() on @p under, its core store under the stress collector.
/// @param under The engine and its mode.
/// @return The harness.
[[nodiscard]] Harness stressedHarness(EngineUnderTest under)
{
    return Harness { fiberRootsComponent(),
                     HarnessOptions { .engine = under.engine,
                                      .mode = under.mode,
                                      .threads = CoreThreads::On,
                                      .collector =
                                          isoline::garbagecollection::testing::makeStressCollector } };
}

/// A thread body that calls the core function @p core of no arguments and keeps what it came to in @p result.
[[nodiscard]] auto coreCaller(ComponentStore& store, isoline::api::Function const& core, CoreResult& result)
{
    return [&store, &core, &result](Thread&) -> std::expected<void, CallError> {
        auto out = std::array<isoline::api::Value, 1> {};
        auto const called = store.coreStore().call(core, {}, out);
        std::ignore = store.pendingTrap().take();
        if (called)
            result.emplace(std::get<isoline::api::I32>(out[0]).bits);
        else
            result.emplace(std::unexpected { called.error() });
        return {};
    };
}

/// The core function a lifted export @p name of @p store's root instance @p instance calls.
[[nodiscard]] isoline::api::Function const& coreOf(ComponentStore& store, uint32_t instance, char const* name)
{
    return isoline::component::runtime::testing::liftedExport(store, instance, name).core;
}

/// The runtime store under @p store's core store.
[[nodiscard]] isoline::runtime::Store& runtimeOf(ComponentStore& store)
{
    return isoline::api::testing::RuntimeAccess::runtimeOf(store.coreStore());
}

/// Whether @p result is the answer @p expected.
[[nodiscard]] bool answered(CoreResult const& result, uint32_t expected)
{
    return result.has_value() && result->has_value() && **result == expected;
}

} // namespace

TEST_CASE("FiberRoots.suspendedFiberKeepsObjects")
{
    // Two threads each hold three boxes, two in locals and one as an operand, while their waits are
    // suspended; a third allocates 101 boxes, each a collection under the stress collector, then wakes both.
    // The suspended frames are roots: each box survives, and the references to it, rewritten in place, read
    // the box where it is now.
    auto const under = GENERATE(from_range(enginesUnderTest()));
    CAPTURE(under.engine, under.mode);
    auto harness = stressedHarness(under);
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto& task = store.resources().tasks().begin(0, TaskExclusivity::Exclusive);
    auto first = CoreResult {};
    auto second = CoreResult {};
    auto churned = CoreResult {};
    auto notified = CoreResult {};
    auto holdingFirst =
        store.scheduler().createThread(task, coreCaller(store, coreOf(store, instance, "hold-one"), first));
    auto holdingSecond =
        store.scheduler().createThread(task, coreCaller(store, coreOf(store, instance, "hold-four"), second));
    auto churning = store.scheduler().createThread(
        task,
        [&,
         churner = coreCaller(store, coreOf(store, instance, "churn"), churned),
         notifier = coreCaller(store, coreOf(store, instance, "notify"), notified)](
            Thread& self) -> std::expected<void, CallError> {
            std::ignore = churner(self);
            return notifier(self);
        });
    REQUIRE(holdingFirst.has_value());
    REQUIRE(holdingSecond.has_value());
    REQUIRE(churning.has_value());
    {
        auto const active = ActiveCall { store };
        auto const scope = store.coreStore().openInvocation();
        REQUIRE(store.scheduler().resume(holdingFirst->get()));
        REQUIRE(store.scheduler().resume(holdingSecond->get()));
        CHECK_FALSE(first.has_value());
        CHECK_FALSE(second.has_value());
        auto const before = runtimeOf(store).completedCollections();
        REQUIRE(store.scheduler().resume(churning->get()));
        // Every one of the churn's allocations collected while both waits were suspended.
        CHECK(runtimeOf(store).completedCollections() - before >= 101);
        CHECK(answered(churned, 0));
        CHECK(answered(notified, 2));
        CHECK(store.scheduler().tick() == TickOutcome::Ran);
        CHECK(store.scheduler().tick() == TickOutcome::Ran);
    }
    store.resources().tasks().end(task.id());
    CHECK(answered(first, 312));
    CHECK(answered(second, 645));
}

TEST_CASE("FiberRoots.resumedFiberReloadsHeapBase")
{
    // A thread keeps a box (as an anyref) and an array of 1,000 i32s in globals, not in its frames, and
    // waits; another's 101 collections move both, ending in the other half than the one they were in. Once
    // resumed, the thread reads the box through a cast and the array's last element: through the heap's base,
    // bound and display index as they are now, not as they were when it suspended (Context's reload set,
    // which the wait's return reloads). An even number of flips would not tell: the host's allocator may give
    // a half the same region back each time, and a window kept from before would read right by chance.
    auto const under = GENERATE(from_range(enginesUnderTest()));
    CAPTURE(under.engine, under.mode);
    auto harness = stressedHarness(under);
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto& task = store.resources().tasks().begin(0, TaskExclusivity::Exclusive);
    auto kept = CoreResult {};
    auto churned = CoreResult {};
    auto notified = CoreResult {};
    auto keeping =
        store.scheduler().createThread(task, coreCaller(store, coreOf(store, instance, "keep"), kept));
    auto churning = store.scheduler().createThread(
        task,
        [&,
         churner = coreCaller(store, coreOf(store, instance, "churn"), churned),
         notifier = coreCaller(store, coreOf(store, instance, "notify"), notified)](
            Thread& self) -> std::expected<void, CallError> {
            std::ignore = churner(self);
            return notifier(self);
        });
    REQUIRE(keeping.has_value());
    REQUIRE(churning.has_value());
    {
        auto const active = ActiveCall { store };
        auto const scope = store.coreStore().openInvocation();
        REQUIRE(store.scheduler().resume(keeping->get()));
        CHECK_FALSE(kept.has_value());
        REQUIRE(store.scheduler().resume(churning->get()));
        CHECK(answered(notified, 1));
        CHECK(store.scheduler().tick() == TickOutcome::Ran);
    }
    store.resources().tasks().end(task.id());
    CHECK(answered(churned, 0));
    CHECK(answered(kept, 49));
}

TEST_CASE("FiberRoots.cancelledFiberReleasesRoots")
{
    // A thread keeps a box in a local alone and waits. While it is suspended, its invocation is a registered
    // root source and a collection keeps the box. Ended without resuming normally, by an interrupt (the
    // store lives on) or by the store's end (unwound, D13), the invocation leaves the store's root sources,
    // and a collection then reclaims the box.
    auto const under = GENERATE(from_range(enginesUnderTest()));
    CAPTURE(under.engine, under.mode);
    auto harness = stressedHarness(under);
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto& task = store.resources().tasks().begin(0, TaskExclusivity::Exclusive);
    auto held = CoreResult {};
    // What the thread finds once its call returned, on its own fiber: how many root sources are registered.
    auto sourcesAfter = std::optional<std::size_t> {};
    auto holding = store.scheduler().createThread(
        task,
        [&, holder = coreCaller(store, coreOf(store, instance, "hold-alone"), held)](
            Thread& self) -> std::expected<void, CallError> {
            auto const called = holder(self);
            sourcesAfter = runtimeOf(store).exceptionRootHolders();
            return called;
        });
    REQUIRE(holding.has_value());
    auto const sourcesBefore = runtimeOf(store).exceptionRootHolders();
    {
        auto const active = ActiveCall { store };
        auto const scope = store.coreStore().openInvocation();
        REQUIRE(store.scheduler().resume(holding->get()));
        REQUIRE_FALSE(held.has_value());
        // Suspended: its invocation is registered, and its box survives a collection.
        CHECK(runtimeOf(store).exceptionRootHolders() == sourcesBefore + 1);
        REQUIRE(
            runtimeOf(store).collect(isoline::garbagecollection::CollectionCause::HostRequest).has_value());
        CHECK(runtimeOf(store).heap().usedBytes() > 0);
    }

    SECTION("interrupted")
    {
        {
            auto const active = ActiveCall { store };
            auto const scope = store.coreStore().openInvocation();
            store.coreStore().interrupter()->interrupt();
            // The interrupt makes the suspended wait ready: the tick resumes it, and the call traps.
            CHECK(store.scheduler().tick() == TickOutcome::Ran);
        }
        REQUIRE(held.has_value());
        CHECK_FALSE(held->has_value());
        REQUIRE(sourcesAfter.has_value());
        CHECK(*sourcesAfter == sourcesBefore);
        CHECK(runtimeOf(store).exceptionRootHolders() == sourcesBefore);
        // The store's interrupt is sticky: the collection pauses at its first poll, and a host's completion
        // finishes it without polling (D7).
        {
            auto const scope = store.coreStore().openInvocation();
            std::ignore = runtimeOf(store).collect(isoline::garbagecollection::CollectionCause::HostRequest);
            REQUIRE(runtimeOf(store)
                        .completePausedCollection(isoline::garbagecollection::PollMode::None)
                        .has_value());
        }
        CHECK(runtimeOf(store).heap().usedBytes() == 0);
        store.resources().tasks().end(task.id());
    }

    SECTION("unwound")
    {
        // The store's end unwinds the suspended thread before the core store goes (D13).
        harness.store.reset();
        REQUIRE(held.has_value());
        CHECK_FALSE(held->has_value());
        REQUIRE(sourcesAfter.has_value());
        CHECK(*sourcesAfter == sourcesBefore);
    }
}
