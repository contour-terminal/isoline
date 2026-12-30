// SPDX-License-Identifier: Apache-2.0
// WaitPolicy::Suspend (P21 Task 19): a guest's memory.atomic.wait suspends its component thread's fiber, so
// that the store's thread runs other component threads meanwhile, and a notify from any OS thread, an
// interrupt, its deadline or the store's unwind ends it on the store's thread.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/binary/testing/Builder.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/Completions.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/FiberWaiting.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/component/runtime/testing/SchedulerFixtures.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/WaiterTable.hpp>
#include <isoline/runtime/Waiting.hpp>
#include <isoline/runtime/testing/ManualWaitEnvironment.hpp>
#include <isoline/testing/JoiningThread.hpp>

using isoline::component::binary::CoreSort;
using isoline::component::binary::PrimitiveValueType;
using isoline::component::binary::Sort;
using isoline::component::binary::testing::ComponentBuilder;
using isoline::component::canonical::PendingTrap;
using isoline::component::canonical::TrapCode;
using isoline::component::runtime::ActiveCall;
using isoline::component::runtime::CallError;
using isoline::component::runtime::FiberWaiter;
using isoline::component::runtime::RunOutcome;
using isoline::component::runtime::Seatless;
using isoline::component::runtime::TaskExclusivity;
using isoline::component::runtime::Thread;
using isoline::component::runtime::ThreadBody;
using isoline::component::runtime::ThreadState;
using isoline::component::runtime::TickOutcome;
using isoline::component::runtime::Waitable;
using isoline::component::runtime::WaitableHasEvent;
using isoline::component::runtime::testing::CoreThreads;
using isoline::component::runtime::testing::Engines;
using isoline::component::runtime::testing::Harness;
using isoline::component::runtime::testing::HarnessOptions;
using isoline::component::runtime::testing::SchedulerHarness;
using isoline::runtime::ExpectedValue;
using isoline::runtime::Interrupter;
using isoline::runtime::MonotonicForever;
using isoline::runtime::MonotonicTime;
using isoline::runtime::ParkTarget;
using isoline::runtime::WaitContext;
using isoline::runtime::WaiterTable;
using isoline::runtime::testing::ManualClock;

namespace
{

/// A wait's result: its outcome, or the core trap.
using WaitResult = std::expected<isoline::runtime::WaitOutcome, isoline::runtime::Trap>;

/// One shared word's waiter table, on a virtual clock, whose waits suspend the fibers of a scheduler.
struct FiberWaits
{
    /// @param scheduler The scheduler whose fibers the waits suspend.
    explicit FiberWaits(isoline::component::runtime::Scheduler& scheduler):
        waiter { scheduler, clock, pending }
    {
    }

    /// What a wait needs: the fiber waiter, the clock, the interrupter.
    [[nodiscard]] WaitContext context() noexcept
    {
        return WaitContext { .waiter = waiter, .clock = clock, .interrupter = interrupter, .maxWaiters = 16 };
    }

    /// Waits on address 0 for 0, for @p timeout nanoseconds.
    [[nodiscard]] WaitResult wait(int64_t timeout) noexcept
    {
        return table.wait(0, ExpectedValue { .value = 0, .widthBytes = 4 }, timeout, context());
    }

    alignas(8) std::array<std::byte, 64> bytes {};
    WaiterTable table { bytes.data() };
    ManualClock clock {};
    Interrupter interrupter {};
    PendingTrap pending {};
    FiberWaiter waiter;
};

/// The least a waitable is: what a test's loop runs until.
struct DoneFlag: Waitable
{
    DoneFlag() = default;

    /// Marks it done.
    void set() noexcept
    {
        setPendingEvent([] { return isoline::component::runtime::Event {}; });
    }
};

} // namespace

TEST_CASE("AsyncThreads.waitSuspendsTheFiber")
{
    auto harness = SchedulerHarness {};
    auto waits = FiberWaits { harness.scheduler() };
    auto outcome = std::optional<WaitResult> {};
    auto& waiting = harness.thread([&](Thread&) -> std::expected<void, CallError> {
        outcome.emplace(waits.wait(-1));
        return {};
    });
    auto notified = std::optional<uint32_t> {};
    auto& notifier = harness.thread([&](Thread&) -> std::expected<void, CallError> {
        notified = waits.table.notify(0, 1);
        return {};
    });

    // The wait suspends its fiber: control is back on the store's thread, the record queued.
    REQUIRE(harness.scheduler().resume(waiting));
    CHECK(waiting.state() == ThreadState::Waiting);
    CHECK_FALSE(outcome.has_value());
    CHECK(waits.table.waiters() == 1);
    // Nothing ready, and no host completion: the suspended wait keeps the loop awaiting, never Idle.
    CHECK(harness.scheduler().tick() == TickOutcome::AwaitingHost);

    // Another component thread runs meanwhile, and notifies: that wakes the loop, never the fiber.
    REQUIRE(harness.scheduler().resume(notifier));
    CHECK(notified == 1);
    CHECK(harness.completions().wakes.load() == 1);
    CHECK_FALSE(outcome.has_value());

    // The loop's tick resumes the woken fiber.
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    REQUIRE(outcome.has_value());
    REQUIRE(outcome->has_value());
    CHECK(**outcome == isoline::runtime::WaitOutcome::Woken);
    CHECK(waits.table.waiters() == 0);
    CHECK(harness.scheduler().tick() == TickOutcome::Idle);
}

TEST_CASE("AsyncThreads.notifyFromOtherThreadResumes")
{
    auto harness = SchedulerHarness {};
    auto waits = FiberWaits { harness.scheduler() };
    auto done = DoneFlag {};
    auto outcome = std::optional<WaitResult> {};
    auto const storeThread = std::this_thread::get_id();
    auto resumedOn = std::optional<std::thread::id> {};
    harness
        .thread([&](Thread&) -> std::expected<void, CallError> {
            outcome.emplace(waits.wait(-1));
            resumedOn = std::this_thread::get_id();
            done.set();
            return {};
        })
        .resumeLater();
    // The loop parks for the suspended wait until a wake; another OS thread notifies once the loop parks.
    auto parked = std::atomic<uint32_t> { 0 };
    harness.completions().onWait = [&]() -> std::expected<void, CallError> {
        parked.store(1, std::memory_order_release);
        parked.notify_all();
        harness.completions().awaitWake(0);
        return {};
    };
    auto notifier = std::thread { [&] {
        parked.wait(0, std::memory_order_acquire);
        CHECK(waits.table.notify(0, 1) == 1);
    } };
    auto const ran = harness.scheduler().runUntil(WaitableHasEvent { &done });
    // Should the loop never have parked, the notifier still ends (and its check fails).
    parked.store(1, std::memory_order_release);
    parked.notify_all();
    notifier.join();

    REQUIRE(ran.has_value());
    CHECK(*ran == RunOutcome::Done);
    CHECK(harness.completions().waits >= 1);
    CHECK(harness.completions().lastSuspended.count == 1);
    CHECK(harness.completions().lastSuspended.earliestDeadline == MonotonicForever);
    REQUIRE(outcome.has_value());
    REQUIRE(outcome->has_value());
    CHECK(**outcome == isoline::runtime::WaitOutcome::Woken);
    // Resumed by the store's loop, on the store's thread, never inline on the notifier's.
    CHECK(resumedOn == storeThread);
    CHECK(waits.table.waiters() == 0);
}

TEST_CASE("AsyncThreads.interruptEndsSuspendedWait")
{
    auto harness = SchedulerHarness {};
    auto waits = FiberWaits { harness.scheduler() };
    auto outcome = std::optional<WaitResult> {};
    auto& waiting = harness.thread([&](Thread&) -> std::expected<void, CallError> {
        outcome.emplace(waits.wait(-1));
        return {};
    });
    REQUIRE(harness.scheduler().resume(waiting));
    REQUIRE(waits.table.waiters() == 1);

    waits.interrupter.interrupt();
    // The interrupt makes the suspended wait ready: the loop resumes it, and the wait traps.
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    REQUIRE(outcome.has_value());
    REQUIRE_FALSE(outcome->has_value());
    CHECK(outcome->error().code == isoline::runtime::TrapCode::Interrupted);
    CHECK(waits.table.waiters() == 0);
}

TEST_CASE("AsyncThreads.anInterruptedStoresWaitNeverSuspends")
{
    // The interrupt came before the wait parks: it ends without a thread to suspend, on the host's stack too.
    auto harness = SchedulerHarness {};
    auto waits = FiberWaits { harness.scheduler() };
    waits.interrupter.interrupt();
    auto const outcome = waits.wait(-1);
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().code == isoline::runtime::TrapCode::Interrupted);
    CHECK(waits.table.waiters() == 0);
    // Nor does a park whose record a notify woke before it: the host's stack, outside any call, would refuse.
    auto record = isoline::runtime::WaitRecord { .waiter = &waits.waiter };
    record.state = isoline::runtime::WaitState::Notified;
    auto const running = Interrupter {};
    waits.waiter.park(record, isoline::runtime::ParkDeadline {}, running);
    CHECK(record.parkEnd == isoline::runtime::ParkEnd::Returned);
}

TEST_CASE("AsyncThreads.timeoutEndsSuspendedWait")
{
    auto harness = SchedulerHarness {};
    auto waits = FiberWaits { harness.scheduler() };
    auto done = DoneFlag {};
    auto outcome = std::optional<WaitResult> {};
    harness
        .thread([&](Thread&) -> std::expected<void, CallError> {
            outcome.emplace(waits.wait(1'000));
            done.set();
            return {};
        })
        .resumeLater();
    // The loop parks until the wait's deadline, not forever: the test's clock moves only there.
    harness.completions().onWait = [&]() -> std::expected<void, CallError> {
        CHECK(harness.completions().lastSuspended.count == 1);
        CHECK(harness.completions().lastSuspended.earliestDeadline == MonotonicTime { 1'000 });
        waits.clock.advance(1'000);
        return {};
    };
    auto const ran = harness.scheduler().runUntil(WaitableHasEvent { &done });

    REQUIRE(ran.has_value());
    CHECK(*ran == RunOutcome::Done);
    CHECK(harness.completions().waits == 1);
    REQUIRE(outcome.has_value());
    REQUIRE(outcome->has_value());
    CHECK(**outcome == isoline::runtime::WaitOutcome::TimedOut);
    CHECK(waits.table.waiters() == 0);
}

TEST_CASE("AsyncThreads.unwindEndsSuspendedWait")
{
    auto harness = SchedulerHarness {};
    auto waits = FiberWaits { harness.scheduler() };
    auto outcome = std::optional<WaitResult> {};
    auto& waiting = harness.thread([&](Thread&) -> std::expected<void, CallError> {
        outcome.emplace(waits.wait(-1));
        return {};
    });
    REQUIRE(harness.scheduler().resume(waiting));
    REQUIRE(waits.table.waiters() == 1);

    // The store's lockdown or end unwinds the fiber: its record leaves the list before its stack goes, and
    // the guest does not go on as if woken: the wait traps, Unwound carried beside.
    harness.scheduler().unwindAll();
    CHECK(waits.table.waiters() == 0);
    REQUIRE(outcome.has_value());
    REQUIRE_FALSE(outcome->has_value());
    CHECK(outcome->error().code == isoline::runtime::TrapCode::HostTrap);
    auto const carried = waits.pending.take();
    REQUIRE(carried.has_value());
    CHECK(carried->code == TrapCode::Unwound);
    // A notify after it finds nobody to wake.
    CHECK(waits.table.notify(0, 1) == 0);
}

TEST_CASE("AsyncThreads.seatlessWaitTraps")
{
    auto harness = SchedulerHarness {};
    auto waits = FiberWaits { harness.scheduler() };

    // On the host's stack, outside any component thread, there is no fiber to suspend.
    auto const onHost = waits.wait(-1);
    REQUIRE_FALSE(onHost.has_value());
    CHECK(onHost.error().code == isoline::runtime::TrapCode::WaitNotAllowed);
    CHECK(waits.table.waiters() == 0);
    // A wait that would not park still compares: no trap.
    auto const unequal =
        waits.table.wait(0, ExpectedValue { .value = 1, .widthBytes = 4 }, -1, waits.context());
    REQUIRE(unequal.has_value());
    CHECK(*unequal == isoline::runtime::WaitOutcome::NotEqual);

    // A call on its caller's stack runs under a seatless thread, which may not block either.
    auto outcome = std::optional<WaitResult> {};
    auto& thread = harness.thread([&](Thread&) -> std::expected<void, CallError> {
        auto seatless = Thread { harness.scheduler(),
                                 harness.tasks().begin(0, TaskExclusivity::Shared),
                                 ThreadBody { Seatless {} } };
        auto* const enclosing = harness.scheduler().exchangeInnermost(&seatless);
        outcome.emplace(waits.wait(-1));
        std::ignore = harness.scheduler().exchangeInnermost(enclosing);
        return {};
    });
    REQUIRE(harness.scheduler().resume(thread));
    REQUIRE(outcome.has_value());
    REQUIRE_FALSE(outcome->has_value());
    CHECK(outcome->error().code == isoline::runtime::TrapCode::WaitNotAllowed);
    CHECK(waits.table.waiters() == 0);
}

namespace
{

/// A component whose core module keeps a shared memory to itself: `wait` waits on its word 0 for 0, for its
/// timeout; `notify` wakes one waiter there.
[[nodiscard]] std::vector<std::byte> sharedMemoryComponent()
{
    auto builder = ComponentBuilder {};
    auto const module = builder.coreModule(isoline::component::runtime::testing::coreModule(R"((module
      (memory 1 1 shared)
      (func (export "wait") (param i64) (result i32)
        (memory.atomic.wait32 (i32.const 0) (i32.const 0) (local.get 0)))
      (func (export "notify") (result i32)
        (memory.atomic.notify (i32.const 0) (i32.const 1)))))"));
    auto const instance = builder.coreInstantiate(module, {});
    auto const waitType = isoline::component::runtime::testing::functionType(
        builder, { PrimitiveValueType::S64 }, PrimitiveValueType::U32);
    auto const notifyType =
        isoline::component::runtime::testing::functionType(builder, {}, PrimitiveValueType::U32);
    std::ignore = builder.exportItem(
        "wait",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(instance, "wait", CoreSort::Func), {}, waitType));
    std::ignore = builder.exportItem(
        "notify",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(instance, "notify", CoreSort::Func), {}, notifyType));
    return builder.build();
}

/// A core call's i32 result, as a component thread made it.
using CoreResult = std::optional<std::expected<uint32_t, isoline::api::CallError>>;

/// A thread entry that calls the core export @p core with @p args and keeps its result in @p result. It takes
/// a trap the call carried (an unwound wait's), as a component call's frames do.
[[nodiscard]] auto coreCaller(isoline::component::runtime::ComponentStore& store,
                              isoline::api::Function const& core,
                              std::vector<isoline::api::Value> args,
                              CoreResult& result)
{
    return [&store, &core, args = std::move(args), &result](Thread&) -> std::expected<void, CallError> {
        auto out = std::array<isoline::api::Value, 1> {};
        auto const called = store.coreStore().call(core, args, out);
        std::ignore = store.pendingTrap().take();
        if (called)
            result.emplace(std::get<isoline::api::I32>(out[0]).bits);
        else
            result.emplace(std::unexpected { called.error() });
        return {};
    };
}

} // namespace

namespace
{

/// A component whose `run`, 100 times, sets its thread's context slot 0 to its argument plus the round, calls
/// `thread.yield` and reads the slot: it returns in how many rounds it read another value.
constexpr auto YieldsBetweenSetAndGet = std::string_view { R"((component
  (core func $get (canon context.get i32 0))
  (core func $set (canon context.set i32 0))
  (core func $yield (canon thread.yield))
  (core module $m
    (import "" "get" (func $get (result i32)))
    (import "" "set" (func $set (param i32)))
    (import "" "yield" (func $yield (result i32)))
    (func (export "run") (param $own i32) (result i32) (local $round i32) (local $wrong i32)
      (loop $again
        (call $set (i32.add (local.get $own) (local.get $round)))
        (drop (call $yield))
        (if (i32.ne (call $get) (i32.add (local.get $own) (local.get $round)))
          (then (local.set $wrong (i32.add (local.get $wrong) (i32.const 1)))))
        (local.set $round (i32.add (local.get $round) (i32.const 1)))
        (br_if $again (i32.lt_u (local.get $round) (i32.const 100))))
      (local.get $wrong)))
  (core instance $i (instantiate $m (with "" (instance
    (export "get" (func $get)) (export "set" (func $set)) (export "yield" (func $yield))))))
  (func (export "run") (param "own" u32) (result u32) (canon lift (core func $i "run"))))
)" };

/// Where the ticks that resume the fibers run.
enum class TicksOn : uint8_t
{
    OneThread,        ///< The test's own OS thread.
    ChangingOsThreads ///< The test's own and new ones in turn, so that each fiber goes on on another.
};

} // namespace

TEST_CASE("AsyncThreads.eachThreadKeepsItsContextSlots")
{
    // Two component threads take turns through thread.yield, each setting and reading context slot 0: each
    // reads what it set, never what the other did, also when its fiber goes on on another OS thread. The
    // compiled engine makes both accesses inline: `run` calls thread.yield alone.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(isoline::component::runtime::testing::enginesWithCompiled()));
    auto const ticksOn = GENERATE(TicksOn::OneThread, TicksOn::ChangingOsThreads);
    CAPTURE(engine, ticksOn);
    auto options = isoline::component::runtime::testing::asyncOptions(engine);
    options.features = options.features.with(isoline::component::ComponentFeature::Threading)
                           .with(isoline::component::ComponentFeature::MoreAsyncBuiltins);
    auto harness =
        Harness { isoline::component::runtime::testing::componentOfText(YieldsBetweenSetAndGet), options };
    if (engine == isoline::api::ExecutionEngine::Compiled)
        CHECK(isoline::component::runtime::testing::compiledCallsIn(harness.component->coreModules()[0], 0)
              == 1);
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const& run = isoline::component::runtime::testing::liftedExport(store, instance, "run").core;
    auto& task = store.resources().tasks().begin(instance, TaskExclusivity::Exclusive);
    auto wrong = std::array<CoreResult, 2> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, wrong.size()))
    {
        auto const own =
            isoline::api::Value { isoline::api::I32 { static_cast<uint32_t>(index + 1) << 16U } };
        auto thread = store.scheduler().createThread(task, coreCaller(store, run, { own }, wrong[index]));
        REQUIRE(thread.has_value());
        thread->get().resumeLater();
    }
    auto ticks = uint32_t { 0 };
    {
        auto const active = ActiveCall { store };
        auto const scope = store.coreStore().openInvocation();
        auto ticked = std::optional<TickOutcome> {};
        auto const tick = [&] {
            auto const outcome = store.scheduler().tick();
            ticked = outcome ? std::optional { *outcome } : std::nullopt;
        };
        while (store.scheduler().liveThreads() != 0)
        {
            // Two ticks here, two there: the fibers alternate, so each one's next turn is elsewhere.
            if (ticksOn == TicksOn::ChangingOsThreads && (ticks / 2) % 2 == 1)
            {
                auto const elsewhere = isoline::testing::JoiningThread { tick };
            }
            else
                tick();
            REQUIRE(ticked == TickOutcome::Ran);
            ++ticks;
        }
    }
    store.resources().tasks().end(task.id());
    CHECK(ticks == 2 * (100 + 1)); // each thread's start, and the end of each of its yields
    for (auto const& result: wrong)
    {
        REQUIRE(result.has_value());
        REQUIRE(result->has_value());
        CHECK(**result == 0);
    }
}

TEST_CASE("AsyncThreads.executorStoreDefaultsToSuspend")
{
    auto harness = Harness { sharedMemoryComponent(), HarnessOptions { .threads = CoreThreads::On } };
    auto& core = harness.store->coreStore();
    CHECK(core.waitPolicy() == isoline::api::WaitPolicy::Suspend);
    CHECK(harness.store->fiberWaitEnvironment().parkTarget() == ParkTarget::Fiber);
    // Its loop parks through a thread's environment, whose clock and interrupt wake the fibers' share.
    CHECK(harness.store->loopWaitEnvironment().parkTarget() == ParkTarget::Thread);
    CHECK(&harness.store->fiberWaitEnvironment().clock() == &harness.store->loopWaitEnvironment().clock());
}

TEST_CASE("AsyncThreads.guestWaitSuspendsItsFiber")
{
    // A core module's own shared memory in a component (P21 Task 0): its guest waits on one component thread
    // while another of the same store runs and notifies it, in every engine.
    auto const engine = GENERATE(from_range(Engines));
    auto harness =
        Harness { sharedMemoryComponent(), HarnessOptions { .engine = engine, .threads = CoreThreads::On } };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const& wait = isoline::component::runtime::testing::liftedExport(store, instance, "wait").core;
    auto const& notify = isoline::component::runtime::testing::liftedExport(store, instance, "notify").core;
    auto& task = store.resources().tasks().begin(0, TaskExclusivity::Exclusive);
    auto waited = CoreResult {};
    auto notified = CoreResult {};
    auto waiting = store.scheduler().createThread(
        task,
        coreCaller(store,
                   wait,
                   { isoline::api::Value { isoline::api::I64 { std::numeric_limits<uint64_t>::max() } } },
                   waited));
    auto notifier = store.scheduler().createThread(task, coreCaller(store, notify, {}, notified));
    REQUIRE(waiting.has_value());
    REQUIRE(notifier.has_value());
    {
        auto const active = ActiveCall { store };
        auto const scope = store.coreStore().openInvocation();
        REQUIRE(store.scheduler().resume(waiting->get()));
        CHECK_FALSE(waited.has_value());
        REQUIRE(store.scheduler().resume(notifier->get()));
        REQUIRE(notified.has_value());
        REQUIRE(notified->has_value());
        CHECK(**notified == 1);
        CHECK(store.scheduler().tick() == TickOutcome::Ran);
    }
    store.resources().tasks().end(task.id());
    REQUIRE(waited.has_value());
    REQUIRE(waited->has_value());
    CHECK(**waited == 0);
}

TEST_CASE("AsyncThreads.guestWaitOnTheHostStackTraps")
{
    // A synchronous export called from the host runs on the host's stack, under a seatless thread: no fiber
    // to suspend, so a wait that would park traps; one that compares unequal or times out at once does not.
    auto harness = Harness { sharedMemoryComponent(), HarnessOptions { .threads = CoreThreads::On } };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const waitFor = [&](int64_t timeout) {
        return isoline::component::runtime::testing::call(
            store, instance, "wait", [&](isoline::component::canonical::ValueBuilder& builder) {
                builder.scalar(timeout);
            });
    };
    CHECK(isoline::component::runtime::testing::u32Result(waitFor(0)) == 2);
    auto const parked = waitFor(-1);
    REQUIRE_FALSE(parked.result.has_value());
    auto const* trap = std::get_if<isoline::component::canonical::Trap>(&parked.result.error());
    REQUIRE(trap != nullptr);
    CHECK(trap->code == TrapCode::Core);
    CHECK(trap->core == isoline::api::TrapCode::WaitNotAllowed);
}

TEST_CASE("AsyncThreads.guestWaitTimesOutOnTheStoresLoop")
{
    // A finite timeout with nothing else ready: the store's loop parks on its own environment until the
    // deadline, the real clock's, and resumes the fiber, which times out.
    auto harness = Harness { sharedMemoryComponent(), HarnessOptions { .threads = CoreThreads::On } };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const& wait = isoline::component::runtime::testing::liftedExport(store, instance, "wait").core;
    auto& task = store.resources().tasks().begin(0, TaskExclusivity::Exclusive);
    auto waited = CoreResult {};
    auto done = DoneFlag {};
    auto waiting = store.scheduler().createThread(
        task,
        [&,
         caller =
             coreCaller(store, wait, { isoline::api::Value { isoline::api::I64 { 2'000'000 } } }, waited)](
            Thread& self) -> std::expected<void, CallError> {
            auto const called = caller(self);
            done.set();
            return called;
        });
    REQUIRE(waiting.has_value());
    waiting->get().resumeLater();
    {
        auto const active = ActiveCall { store };
        auto const scope = store.coreStore().openInvocation();
        auto const ran = store.scheduler().runUntil(WaitableHasEvent { &done });
        REQUIRE(ran.has_value());
        CHECK(*ran == RunOutcome::Done);
    }
    store.resources().tasks().end(task.id());
    REQUIRE(waited.has_value());
    REQUIRE(waited->has_value());
    CHECK(**waited == 2);
}

TEST_CASE("AsyncThreads.storeEndUnwindsAGuestWait")
{
    // The store goes while a guest waits on a fiber: its record leaves the memory's queue as the fiber
    // unwinds, so no notify finds it.
    auto harness = Harness { sharedMemoryComponent(), HarnessOptions { .threads = CoreThreads::On } };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const& wait = isoline::component::runtime::testing::liftedExport(store, instance, "wait").core;
    auto& task = store.resources().tasks().begin(0, TaskExclusivity::Exclusive);
    auto waited = CoreResult {};
    auto waiting = store.scheduler().createThread(
        task,
        coreCaller(store,
                   wait,
                   { isoline::api::Value { isoline::api::I64 { std::numeric_limits<uint64_t>::max() } } },
                   waited));
    REQUIRE(waiting.has_value());
    {
        auto const active = ActiveCall { store };
        auto const scope = store.coreStore().openInvocation();
        REQUIRE(store.scheduler().resume(waiting->get()));
    }
    CHECK_FALSE(waited.has_value());
    CHECK(store.scheduler().liveThreads() == 1);
    harness.store.reset();
    REQUIRE(waited.has_value());
    CHECK_FALSE(waited->has_value());
}

namespace
{

/// A component whose core module holds exceptions across a wait (C1): `hold` makes three exceptions of
/// payloads 1, 2 and 3, keeps two in locals and one as an operand, waits on its shared word 0, then throws
/// each again and answers their payloads as 100 * third + 10 * first + second (312); `churn` throws and
/// catches eight exceptions of payload 99, which fill a small arena so that it sweeps; `notify` wakes one
/// waiter.
[[nodiscard]] std::vector<std::byte> exceptionHoldingComponent()
{
    auto builder = ComponentBuilder {};
    auto const module = builder.coreModule(isoline::component::runtime::testing::coreModule(R"((module
      (memory 1 1 shared)
      (tag $e (param i32))
      (func $make (param i32) (result exnref)
        (block $caught (result exnref)
          (try_table (catch_all_ref $caught) (throw $e (local.get 0)))
          unreachable))
      (func $payload (param exnref) (result i32)
        (block $caught (result i32)
          (try_table (catch $e $caught) (throw_ref (local.get 0)))
          unreachable))
      (func (export "hold") (result i32) (local $first exnref) (local $second exnref)
        (local.set $first (call $make (i32.const 1)))
        (local.set $second (call $make (i32.const 2)))
        (call $make (i32.const 3))
        (drop (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const -1)))
        (i32.mul (call $payload) (i32.const 100))
        (i32.mul (call $payload (local.get $first)) (i32.const 10))
        (i32.add)
        (call $payload (local.get $second))
        (i32.add))
      (func (export "churn") (result i32) (local $left i32)
        (local.set $left (i32.const 8))
        (loop $again
          (block $caught (try_table (catch_all $caught) (throw $e (i32.const 99))))
          (local.set $left (i32.sub (local.get $left) (i32.const 1)))
          (br_if $again (local.get $left)))
        (local.get $left))
      (func (export "notify") (result i32)
        (memory.atomic.notify (i32.const 0) (i32.const 1)))))"));
    auto const instance = builder.coreInstantiate(module, {});
    auto const resultType =
        isoline::component::runtime::testing::functionType(builder, {}, PrimitiveValueType::U32);
    for (auto const* name: { "hold", "churn", "notify" })
        std::ignore = builder.exportItem(
            name,
            Sort::Func,
            builder.canonLift(builder.aliasCoreExport(instance, name, CoreSort::Func), {}, resultType));
    return builder.build();
}

} // namespace

TEST_CASE("AsyncThreads.suspendedWaitKeepsItsExceptionRoots")
{
    // One component thread holds exceptions in locals and an operand while its wait is suspended; another
    // of the same store throws until the small arena sweeps, then notifies. The sweep reads the waiting
    // thread's frames at its wait (a safepoint, as a host call is), so its exceptions survive with their
    // payloads, in every engine.
    auto const engine = GENERATE(from_range(isoline::component::runtime::testing::enginesWithCompiled()));
    CAPTURE(engine);
    auto harness = Harness { exceptionHoldingComponent(),
                             HarnessOptions { .engine = engine,
                                              .storeLimits = isoline::api::StoreLimits { .maxExceptions = 4 },
                                              .threads = CoreThreads::On } };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const& hold = isoline::component::runtime::testing::liftedExport(store, instance, "hold").core;
    auto const& churn = isoline::component::runtime::testing::liftedExport(store, instance, "churn").core;
    auto const& notify = isoline::component::runtime::testing::liftedExport(store, instance, "notify").core;
    auto& task = store.resources().tasks().begin(0, TaskExclusivity::Exclusive);
    auto held = CoreResult {};
    auto churned = CoreResult {};
    auto notified = CoreResult {};
    auto holding = store.scheduler().createThread(task, coreCaller(store, hold, {}, held));
    auto churning = store.scheduler().createThread(
        task,
        [&,
         churner = coreCaller(store, churn, {}, churned),
         notifier = coreCaller(store, notify, {}, notified)](Thread& self) -> std::expected<void, CallError> {
            std::ignore = churner(self);
            return notifier(self);
        });
    REQUIRE(holding.has_value());
    REQUIRE(churning.has_value());
    {
        auto const active = ActiveCall { store };
        auto const scope = store.coreStore().openInvocation();
        REQUIRE(store.scheduler().resume(holding->get()));
        CHECK_FALSE(held.has_value());
        REQUIRE(store.scheduler().resume(churning->get()));
        CHECK(store.scheduler().tick() == TickOutcome::Ran);
    }
    store.resources().tasks().end(task.id());
    REQUIRE(churned.has_value());
    REQUIRE(churned->has_value());
    CHECK(**churned == 0);
    REQUIRE(notified.has_value());
    REQUIRE(notified->has_value());
    CHECK(**notified == 1);
    REQUIRE(held.has_value());
    REQUIRE(held->has_value());
    CHECK(**held == 312);
}

namespace
{

/// A component whose core module has an unshared memory 0 and a shared memory 1 (C2): `waitThenRead` waits on
/// memory 1's word 0, then answers memory 0's words at 0 and at 70000 added; `growAndNotify` grows memory 0
/// from one page to 64, which moves a heap memory, writes 1 and 41 there, and wakes one waiter on memory 1.
[[nodiscard]] std::vector<std::byte> growingMemoryComponent()
{
    auto builder = ComponentBuilder {};
    auto const module = builder.coreModule(isoline::component::runtime::testing::coreModule(R"((module
      (memory $plain 1 100)
      (memory $shared 1 1 shared)
      (func (export "waitThenRead") (result i32)
        (drop (memory.atomic.wait32 $shared (i32.const 0) (i32.const 0) (i64.const -1)))
        (i32.add (i32.load $plain (i32.const 0)) (i32.load $plain (i32.const 70000))))
      (func (export "growAndNotify") (result i32)
        (drop (memory.grow $plain (i32.const 63)))
        (i32.store $plain (i32.const 0) (i32.const 1))
        (i32.store $plain (i32.const 70000) (i32.const 41))
        (memory.atomic.notify $shared (i32.const 0) (i32.const 1)))))"));
    auto const instance = builder.coreInstantiate(module, {});
    auto const resultType =
        isoline::component::runtime::testing::functionType(builder, {}, PrimitiveValueType::U32);
    std::ignore = builder.exportItem(
        "wait-then-read",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(instance, "waitThenRead", CoreSort::Func), {}, resultType));
    std::ignore = builder.exportItem(
        "grow-and-notify",
        Sort::Func,
        builder.canonLift(
            builder.aliasCoreExport(instance, "growAndNotify", CoreSort::Func), {}, resultType));
    return builder.build();
}

} // namespace

TEST_CASE("AsyncThreads.suspendedWaitSeesMemoryZeroGrown")
{
    // Another component thread of the store grows memory 0 while a wait on memory 1 is suspended, which moves
    // a heap memory: the waiting thread reads memory 0 where it is now, with its new length, in every engine.
    auto const engine = GENERATE(from_range(isoline::component::runtime::testing::enginesWithCompiled()));
    CAPTURE(engine);
    auto harness =
        Harness { growingMemoryComponent(), HarnessOptions { .engine = engine, .threads = CoreThreads::On } };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const& wait =
        isoline::component::runtime::testing::liftedExport(store, instance, "wait-then-read").core;
    auto const& grow =
        isoline::component::runtime::testing::liftedExport(store, instance, "grow-and-notify").core;
    auto& task = store.resources().tasks().begin(0, TaskExclusivity::Exclusive);
    auto read = CoreResult {};
    auto notified = CoreResult {};
    auto waiting = store.scheduler().createThread(task, coreCaller(store, wait, {}, read));
    auto growing = store.scheduler().createThread(task, coreCaller(store, grow, {}, notified));
    REQUIRE(waiting.has_value());
    REQUIRE(growing.has_value());
    {
        auto const active = ActiveCall { store };
        auto const scope = store.coreStore().openInvocation();
        REQUIRE(store.scheduler().resume(waiting->get()));
        CHECK_FALSE(read.has_value());
        REQUIRE(store.scheduler().resume(growing->get()));
        CHECK(store.scheduler().tick() == TickOutcome::Ran);
    }
    store.resources().tasks().end(task.id());
    REQUIRE(notified.has_value());
    REQUIRE(notified->has_value());
    CHECK(**notified == 1);
    REQUIRE(read.has_value());
    REQUIRE(read->has_value());
    CHECK(**read == 42);
}

namespace
{

/// The shared memory of a component's only core memory, which a test notifies from another OS thread.
[[nodiscard]] std::shared_ptr<isoline::runtime::SharedLinearMemory> onlySharedMemory(
    isoline::component::runtime::ComponentStore& store)
{
    auto shared = isoline::api::testing::RuntimeAccess::runtimeOf(store.coreStore()).memory(0).shared();
    REQUIRE(shared != nullptr);
    return shared;
}

/// The timeout the real-loop waits below take: long enough that a wait ending by it is a loop that missed its
/// wake, short enough that such a failure does not hang the run.
constexpr auto BackstopNanoseconds = int64_t { 10'000'000'000 };

/// What a guest wait of sharedMemoryComponent() on a thread of its own, run by the store's real loop, came
/// to, while @p other acts from another OS thread once the wait is queued and the loop had time to park.
struct RealLoopWait
{
    std::expected<RunOutcome, CallError> ran;    ///< What the loop's runUntil() returned.
    CoreResult waited;                           ///< The guest wait's result; none while it is suspended.
    std::chrono::steady_clock::duration took {}; ///< How long the loop ran.
};

template <typename Other>
[[nodiscard]] RealLoopWait waitOnTheRealLoop(Harness& harness, Other other)
{
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const& wait = isoline::component::runtime::testing::liftedExport(store, instance, "wait").core;
    auto const shared = onlySharedMemory(store);
    auto& task = store.resources().tasks().begin(0, TaskExclusivity::Exclusive);
    auto result = RealLoopWait { .ran = RunOutcome::Idle, .waited = {}, .took = {} };
    auto waited = CoreResult {};
    auto done = DoneFlag {};
    auto waiting = store.scheduler().createThread(
        task,
        [&,
         caller = coreCaller(
             store, wait, { isoline::api::Value { isoline::api::I64 { BackstopNanoseconds } } }, waited)](
            Thread& self) -> std::expected<void, CallError> {
            auto const called = caller(self);
            done.set();
            return called;
        });
    REQUIRE(waiting.has_value());
    waiting->get().resumeLater();
    auto acting = std::thread { [&] {
        while (shared->waiters().waiters() == 0)
            std::this_thread::sleep_for(std::chrono::milliseconds { 1 });
        // By then the loop has long parked on its own environment: no tick is left to see the wake.
        std::this_thread::sleep_for(std::chrono::milliseconds { 50 });
        other(store, *shared);
    } };
    auto const began = std::chrono::steady_clock::now();
    {
        auto const active = ActiveCall { store };
        auto const scope = store.coreStore().openInvocation();
        result.ran = store.scheduler().runUntil(WaitableHasEvent { &done });
    }
    result.took = std::chrono::steady_clock::now() - began;
    acting.join();
    result.waited = waited;
    // A wait still suspended unwinds with the store, while what its thread writes to is still here.
    if (waited.has_value())
        store.resources().tasks().end(task.id());
    else
        harness.store.reset();
    return result;
}

} // namespace

TEST_CASE("AsyncThreads.notifyFromOtherThreadWakesTheRealLoop")
{
    // The store's own loop parks on its own wait environment (a futex where the host has one, else slices)
    // for a guest wait suspended on a fiber; a notify from another OS thread wakes it there, and the guest's
    // wait ends woken, long before its backstop timeout.
    auto harness = Harness { sharedMemoryComponent(), HarnessOptions { .threads = CoreThreads::On } };
    auto notified = std::atomic<uint32_t> { 0 };
    auto const outcome = waitOnTheRealLoop(
        harness,
        [&](isoline::component::runtime::ComponentStore&, isoline::runtime::SharedLinearMemory& shared) {
            notified = shared.waiters().notify(0, 1);
        });
    CHECK(notified == 1);
    REQUIRE(outcome.ran.has_value());
    CHECK(*outcome.ran == RunOutcome::Done);
    REQUIRE(outcome.waited.has_value());
    REQUIRE(outcome.waited->has_value());
    CHECK(**outcome.waited == 0);
    CHECK(outcome.took < std::chrono::seconds { 5 });
}

TEST_CASE("AsyncThreads.interruptWakesTheRealLoop")
{
    // An interrupt from another OS thread while a guest wait is suspended wakes the store's parked loop,
    // which ends Interrupted at once, the fiber still suspended (it unwinds with the store).
    auto harness = Harness { sharedMemoryComponent(), HarnessOptions { .threads = CoreThreads::On } };
    auto const outcome = waitOnTheRealLoop(
        harness,
        [](isoline::component::runtime::ComponentStore& store, isoline::runtime::SharedLinearMemory&) {
            store.coreStore().interrupter()->interrupt();
        });
    REQUIRE_FALSE(outcome.ran.has_value());
    auto const* trap = std::get_if<isoline::component::canonical::Trap>(&outcome.ran.error());
    REQUIRE(trap != nullptr);
    CHECK(trap->code == TrapCode::Interrupted);
    CHECK_FALSE(outcome.waited.has_value());
    CHECK(outcome.took < std::chrono::seconds { 5 });
}

namespace
{

/// A component whose `waitThenSpin` counts a loop down from 500, waits on its shared word 0 for its argument,
/// then counts the loop down from 1000; and whose `spinThenNotify` counts it down from 1000, then wakes one
/// waiter: what a step count compares.
[[nodiscard]] std::vector<std::byte> spinningComponent()
{
    auto builder = ComponentBuilder {};
    auto const module = builder.coreModule(isoline::component::runtime::testing::coreModule(R"((module
      (memory 1 1 shared)
      (func $spin (param $left i32)
        (loop $again
          (local.set $left (i32.sub (local.get $left) (i32.const 1)))
          (br_if $again (local.get $left))))
      (func (export "waitThenSpin") (param i32) (result i32)
        (call $spin (i32.const 500))
        (drop (memory.atomic.wait32 (i32.const 0) (local.get 0) (i64.const -1)))
        (call $spin (i32.const 1000))
        (i32.const 0))
      (func (export "spinThenNotify") (result i32)
        (call $spin (i32.const 1000))
        (memory.atomic.notify (i32.const 0) (i32.const 1)))))"));
    auto const instance = builder.coreInstantiate(module, {});
    auto const waitType = isoline::component::runtime::testing::functionType(
        builder, { PrimitiveValueType::U32 }, PrimitiveValueType::U32);
    auto const notifyType =
        isoline::component::runtime::testing::functionType(builder, {}, PrimitiveValueType::U32);
    std::ignore = builder.exportItem(
        "wait-then-spin",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(instance, "waitThenSpin", CoreSort::Func), {}, waitType));
    std::ignore = builder.exportItem(
        "spin-then-notify",
        Sort::Func,
        builder.canonLift(
            builder.aliasCoreExport(instance, "spinThenNotify", CoreSort::Func), {}, notifyType));
    return builder.build();
}

} // namespace

namespace
{

/// The steps one invocation scope of two component threads of @p harness's spinningComponent() takes: one
/// calls `waitThenSpin` expecting @p expected (0 suspends it until the other's notify, 1 compares unequal at
/// once), the other `spinThenNotify`.
[[nodiscard]] uint64_t stepsOfTwoThreads(Harness& harness, uint32_t expected)
{
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const& wait =
        isoline::component::runtime::testing::liftedExport(store, instance, "wait-then-spin").core;
    auto const& notify =
        isoline::component::runtime::testing::liftedExport(store, instance, "spin-then-notify").core;
    auto& task = store.resources().tasks().begin(0, TaskExclusivity::Exclusive);
    auto waited = CoreResult {};
    auto notified = CoreResult {};
    auto waiting = store.scheduler().createThread(
        task, coreCaller(store, wait, { isoline::api::Value { isoline::api::I32 { expected } } }, waited));
    auto notifier = store.scheduler().createThread(task, coreCaller(store, notify, {}, notified));
    REQUIRE(waiting.has_value());
    REQUIRE(notifier.has_value());
    {
        auto const active = ActiveCall { store };
        auto const scope = store.coreStore().openInvocation();
        REQUIRE(store.scheduler().resume(waiting->get()));
        CHECK(waited.has_value() == (expected != 0));
        REQUIRE(store.scheduler().resume(notifier->get()));
        if (expected == 0)
            CHECK(store.scheduler().tick() == TickOutcome::Ran);
    }
    store.resources().tasks().end(task.id());
    REQUIRE(waited.has_value());
    REQUIRE(waited->has_value());
    REQUIRE(notified.has_value());
    REQUIRE(notified->has_value());
    CHECK(**notified == (expected == 0 ? 1U : 0U));
    return store.coreStore().used(isoline::api::Limit::Steps);
}

} // namespace

TEST_CASE("AsyncThreads.suspensionNeitherLosesNorDoublesSteps")
{
    // Two component threads of one invocation scope: one spins, waits, suspended while the other spins and
    // notifies, then spins again. The store's step count is the reference interpreter's for the same calls
    // with a wait that compares unequal, as every engine polls at the same places: the interpreter's
    // countdown committed and reloaded around the wait, the compiled stub's lease settled and lent again, so
    // neither thread's steps are lost nor counted twice.
    auto reference = Harness { spinningComponent(),
                               HarnessOptions { .engine = isoline::api::ExecutionEngine::Reference,
                                                .threads = CoreThreads::On } };
    auto const oracle = stepsOfTwoThreads(reference, 1);
    CHECK(oracle > 2500);
    auto const engine = GENERATE(from_range(isoline::component::runtime::testing::enginesWithCompiled()));
    CAPTURE(engine);
    auto harness =
        Harness { spinningComponent(), HarnessOptions { .engine = engine, .threads = CoreThreads::On } };
    CHECK(stepsOfTwoThreads(harness, 1) == oracle);
    CHECK(stepsOfTwoThreads(harness, 0) == oracle);
}

namespace
{

/// A component whose `run` waits on its shared word 0, sets word 4 once it goes on, takes square roots for
/// some microseconds, then counts an endless loop's iterations at address 8. Nothing between the wait and the
/// loop's first back edge charges a step.
[[nodiscard]] std::vector<std::byte> waitThenLoopComponent()
{
    auto builder = ComponentBuilder {};
    auto roots = std::string {};
    for ([[maybe_unused]] auto const root: std::views::iota(0, 2'000))
        roots += "(local.set 1 (f64.sqrt (local.get 1)))";
    auto const module = builder.coreModule(isoline::component::runtime::testing::coreModule(R"((module
      (memory 1 1 shared)
      (func (export "run") (result i32) (local i64 f64)
        (local.set 1 (f64.load (i32.const 24)))
        (drop (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const -1)))
        (i32.atomic.store (i32.const 4) (i32.const 1))
        )" + roots + R"(
        (f64.store (i32.const 16) (local.get 1))
        (loop $again
          (local.set 0 (i64.add (local.get 0) (i64.const 1)))
          (i64.atomic.store (i32.const 8) (local.get 0))
          (br $again))
        (unreachable))))"));
    auto const instance = builder.coreInstantiate(module, {});
    auto const type =
        isoline::component::runtime::testing::functionType(builder, {}, PrimitiveValueType::U32);
    std::ignore = builder.exportItem(
        "run",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(instance, "run", CoreSort::Func), {}, type));
    return builder.build();
}

} // namespace

TEST_CASE("AsyncThreads.aResumedFibersLoopIsInterruptedUnderAFreshBudget")
{
    // A fiber suspends in a wait and goes on inside a later invocation, which began a fresh step budget: its
    // loop may poll with the whole budget left, the highest countdown there is, which no function's entry has
    // charged. An interrupt from another thread stops it there as anywhere, and every back edge but the last
    // charged a step.
    auto const engine = GENERATE(from_range(isoline::component::runtime::testing::enginesWithCompiled()));
    CAPTURE(engine);
    auto const component = waitThenLoopComponent();
    for (auto const round: std::views::iota(0, 20))
    {
        CAPTURE(round);
        auto harness = Harness { component, HarnessOptions { .engine = engine, .threads = CoreThreads::On } };
        auto& store = *harness.store;
        auto const instance = harness.instance();
        auto const& run = isoline::component::runtime::testing::liftedExport(store, instance, "run").core;
        auto const shared = onlySharedMemory(store);
        auto& task = store.resources().tasks().begin(0, TaskExclusivity::Exclusive);
        auto ended = CoreResult {};
        auto running = store.scheduler().createThread(task, coreCaller(store, run, {}, ended));
        REQUIRE(running.has_value());
        {
            auto const active = ActiveCall { store };
            auto const scope = store.coreStore().openInvocation();
            REQUIRE(store.scheduler().resume(running->get()));
            REQUIRE_FALSE(ended.has_value());
            CHECK(store.coreStore().used(isoline::api::Limit::Steps) > 0);
        }
        // The first rounds interrupt as soon as the fiber went on, most often ahead of its loop's first poll.
        // Were it never to go on, the thread gives up in the end, so that the case fails rather than hangs.
        auto const interrupter = store.coreStore().interrupter();
        auto const interrupting = isoline::testing::JoiningThread { [shared, interrupter, round] {
            auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds { 60 };
            while (isoline::runtime::AtomicCell::load<std::memory_order_seq_cst, uint32_t>(shared->base() + 4)
                       == 0
                   && std::chrono::steady_clock::now() < deadline)
                std::this_thread::yield();
            if (round >= 10)
                std::this_thread::sleep_for(std::chrono::microseconds { round * 10 });
            interrupter->interrupt();
        } };
        {
            auto const active = ActiveCall { store };
            auto const scope = store.coreStore().openInvocation();
            CHECK(store.coreStore().used(isoline::api::Limit::Steps) == 0);
            CHECK(shared->waiters().notify(0, 1) == 1);
            CHECK(store.scheduler().tick() == TickOutcome::Ran);
        }
        store.resources().tasks().end(task.id());
        REQUIRE(ended.has_value());
        REQUIRE_FALSE(ended->has_value());
        CHECK(ended->error().failure() == isoline::api::CallFailure::Interrupted);
        auto const iterations =
            isoline::runtime::AtomicCell::load<std::memory_order_seq_cst, uint64_t>(shared->base() + 8);
        CHECK(iterations >= 1);
        CHECK(store.coreStore().used(isoline::api::Limit::Steps) + 1 == iterations);
    }
}

namespace
{

/// A host whose loop parks as the component store's does (StoreCompletions::wait()): attached to a real
/// completion queue, for a wake() too while a wait is suspended, then parked on a real waiter, here for two
/// seconds at the most. Nothing is ever outstanding or posted. What runs right before the attach is the
/// test's: what lands between the loop's tick and its park.
class QueueParkedLoop final: public isoline::component::runtime::IHostCompletions
{
  public:
    [[nodiscard]] std::expected<void, CallError> drain() override { return {}; }
    [[nodiscard]] uint32_t outstanding() const noexcept override { return 0; }
    [[nodiscard]] uint32_t outstandingOf(uint32_t /*instance*/) const noexcept override { return 0; }

    [[nodiscard]] std::expected<void, CallError> wait(
        isoline::component::runtime::SuspendedWaits const& suspended) override
    {
        REQUIRE(suspended.count == 1);
        if (beforeAttach)
            std::exchange(beforeAttach, {})();
        auto record = isoline::runtime::WaitRecord { .waiter = &_environment.waiter() };
        auto const now = _environment.clock().now();
        auto const deadline = isoline::runtime::ParkDeadline {
            .until = isoline::runtime::MonotonicTime { now.nanoseconds + 2'000'000'000 }, .readAt = now
        };
        {
            auto const attached = _queue->attach(record, isoline::component::runtime::LoopWakes::AlsoWake);
            _environment.waiter().park(record, deadline, _interrupter);
        }
        parksEndedByAWake += record.state.load() != isoline::runtime::WaitState::Queued ? 1 : 0;
        ++parks;
        return {};
    }

    [[nodiscard]] isoline::runtime::MonotonicTime now() const noexcept override
    {
        return _environment.clock().now();
    }

    void wake() noexcept override { _queue->wake(); }

    std::function<void()> beforeAttach {}; ///< What runs once, between the loop's tick and its attach.
    uint32_t parks = 0;                    ///< How often the loop parked.
    uint32_t parksEndedByAWake = 0;        ///< Of those, how many a wake ended, not the deadline.

  private:
    std::shared_ptr<isoline::component::runtime::CompletionQueue> _queue =
        isoline::component::runtime::CompletionQueue::create(
            std::make_shared<isoline::component::canonical::LiveBytesBudget>(uint64_t { 1 } << 20));
    isoline::runtime::SystemWaitEnvironment _environment { std::chrono::milliseconds { 1 } };
    Interrupter _interrupter {};
};

} // namespace

TEST_CASE("AsyncThreads.wakeBetweenTickAndAttachIsNotLost")
{
    // The loop's tick finds the suspended wait not ready yet; its notify lands before the loop attaches to
    // park. The wake finds no wait attached, so the queue keeps it, and the attach is woken at once.
    auto loop = QueueParkedLoop {};
    auto harness = SchedulerHarness { isoline::component::runtime::testing::SchedulerHarnessOptions {
        .completions = &loop } };
    auto waits = FiberWaits { harness.scheduler() };
    auto done = DoneFlag {};
    auto outcome = std::optional<WaitResult> {};
    harness
        .thread([&](Thread&) -> std::expected<void, CallError> {
            outcome.emplace(waits.wait(-1));
            done.set();
            return {};
        })
        .resumeLater();
    auto notified = uint32_t { 0 };
    loop.beforeAttach = [&] {
        notified = waits.table.notify(0, 1);
    };
    auto const ran = harness.scheduler().runUntil(WaitableHasEvent { &done });

    REQUIRE(ran.has_value());
    CHECK(*ran == RunOutcome::Done);
    CHECK(notified == 1);
    CHECK(loop.parks == 1);
    CHECK(loop.parksEndedByAWake == 1);
    REQUIRE(outcome.has_value());
    REQUIRE(outcome->has_value());
    CHECK(**outcome == isoline::runtime::WaitOutcome::Woken);
}
