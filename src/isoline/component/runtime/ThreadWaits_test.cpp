// SPDX-License-Identifier: Apache-2.0
// The waits that take a thread (Waitable::waitForPendingEvent, WaitableSet::wait and waitFromCallback) and a
// task's start, return and cancel through its ITaskCaller.
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/Limits.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/HandleTable.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/component/runtime/testing/SchedulerFixtures.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>

using isoline::component::ComponentLimits;
using isoline::component::canonical::LiveBytesBudget;
using isoline::component::canonical::Trap;
using isoline::component::canonical::TrapCode;
using isoline::component::canonical::ValueBuilder;
using isoline::component::canonical::Values;
using isoline::component::runtime::CallArguments;
using isoline::component::runtime::CallError;
using isoline::component::runtime::CanBlock;
using isoline::component::runtime::CancelDelivery;
using isoline::component::runtime::CancelHandle;
using isoline::component::runtime::Cancellable;
using isoline::component::runtime::ComponentInstanceState;
using isoline::component::runtime::Event;
using isoline::component::runtime::EventCode;
using isoline::component::runtime::HandleBudget;
using isoline::component::runtime::ITaskCaller;
using isoline::component::runtime::Subtask;
using isoline::component::runtime::SyncWaiter;
using isoline::component::runtime::Task;
using isoline::component::runtime::TaskExclusivity;
using isoline::component::runtime::TaskId;
using isoline::component::runtime::TaskTable;
using isoline::component::runtime::Thread;
using isoline::component::runtime::ThreadState;
using isoline::component::runtime::TickOutcome;
using isoline::component::runtime::Waitable;
using isoline::component::runtime::WaitableSet;
using isoline::component::runtime::testing::SchedulerHarness;
using isoline::component::types::TypeArena;

namespace
{

/// The least a waitable is.
struct TestWaitable: Waitable
{
    TestWaitable() = default;
};

/// What a thread's wait ended in: the event it took, or the trap.
using WaitOutcome = std::optional<std::expected<Event, Trap>>;

/// A thread entry that runs @p wait once and keeps what it returned in @p outcome.
template <typename Wait>
[[nodiscard]] auto waiting(WaitOutcome& outcome, Wait wait)
{
    return [&outcome, wait = std::move(wait)](Thread& self) -> std::expected<void, CallError> {
        outcome.emplace(wait(self));
        return {};
    };
}

/// How a FakeCaller's call was resolved.
enum class Resolution : uint8_t
{
    Returned,  ///< With results.
    Cancelled, ///< Without (nullopt).
};

/// An ITaskCaller that supplies no arguments and records each resolution.
class FakeCaller final: public ITaskCaller
{
  public:
    [[nodiscard]] std::expected<CallArguments, CallError> start() override
    {
        ++started;
        auto builder = ValueBuilder { _arena, {}, _budget };
        auto built = builder.finish();
        REQUIRE(built.has_value());
        return CallArguments { std::move(*built) };
    }

    [[nodiscard]] std::expected<void, CallError> resolve(std::optional<Values> results) override
    {
        resolutions.push_back(results.has_value() ? Resolution::Returned : Resolution::Cancelled);
        return {};
    }

    /// An empty result list.
    [[nodiscard]] Values results()
    {
        auto builder = ValueBuilder { _arena, {}, _budget };
        auto built = builder.finish();
        REQUIRE(built.has_value());
        return std::move(*built);
    }

    int started = 0;                        ///< The start() calls.
    std::vector<Resolution> resolutions {}; ///< The resolve() calls, in order.

  private:
    TypeArena _arena { ComponentLimits {} };
    std::shared_ptr<LiveBytesBudget> _budget = std::make_shared<LiveBytesBudget>(uint64_t { 1 } << 20);
};

} // namespace

TEST_CASE("Waitables.waitForPendingEventSuspendsUntilTheEvent")
{
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto waitable = TestWaitable {};
    auto outcome = WaitOutcome {};
    auto& thread =
        harness.thread(waiting(outcome, [&](Thread& self) { return waitable.waitForPendingEvent(self); }));
    REQUIRE(harness.scheduler().resume(thread));
    CHECK_FALSE(outcome.has_value());
    CHECK(thread.state() == ThreadState::Waiting);
    CHECK(waitable.syncWaiter() == SyncWaiter::Waiting);
    CHECK(harness.scheduler().tick() == TickOutcome::Idle);
    waitable.setPendingEvent([] { return Event { .code = EventCode::Subtask, .p1 = 3, .p2 = 2 }; });
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    REQUIRE(outcome.has_value());
    CHECK(*outcome == Event { .code = EventCode::Subtask, .p1 = 3, .p2 = 2 });
    CHECK_FALSE(waitable.hasPendingEvent());
    CHECK(waitable.syncWaiter() == SyncWaiter::None);
}

TEST_CASE("Waitables.waitForPendingEventNeverReturnsEarly")
{
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto waitable = TestWaitable {};
    waitable.setPendingEvent([] { return Event { .code = EventCode::FutureRead, .p1 = 1, .p2 = 0 }; });
    auto outcome = WaitOutcome {};
    auto& thread =
        harness.thread(waiting(outcome, [&](Thread& self) { return waitable.waitForPendingEvent(self); }));
    REQUIRE(harness.scheduler().resume(thread));
    // Pending already, yet the wait suspended (D9).
    CHECK_FALSE(outcome.has_value());
    CHECK(thread.ready());
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    REQUIRE(outcome.has_value());
    CHECK(*outcome == Event { .code = EventCode::FutureRead, .p1 = 1, .p2 = 0 });
}

TEST_CASE("Waitables.waitForPendingEventInASetTraps")
{
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto set = WaitableSet {};
    auto waitable = TestWaitable {};
    waitable.join(&set);
    auto outcome = WaitOutcome {};
    auto& thread =
        harness.thread(waiting(outcome, [&](Thread& self) { return waitable.waitForPendingEvent(self); }));
    REQUIRE(harness.scheduler().resume(thread));
    // Refused before it suspends: the thread ran to its end.
    REQUIRE(outcome.has_value());
    REQUIRE_FALSE(outcome->has_value());
    CHECK(outcome->error().code == TrapCode::WaitableSyncAndAsync);
    CHECK(waitable.syncWaiter() == SyncWaiter::None);
    CHECK(harness.scheduler().liveThreads() == 0);
}

TEST_CASE("Waitables.setWaitCountsItsWaiter")
{
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto set = WaitableSet {};
    auto first = TestWaitable {};
    auto second = TestWaitable {};
    first.join(&set);
    second.join(&set);
    auto outcome = WaitOutcome {};
    auto& thread = harness.thread(waiting(outcome, [&](Thread& self) { return set.wait(self); }));
    REQUIRE(harness.scheduler().resume(thread));
    CHECK(set.waiting() == 1);
    CHECK(set.drop().error().code == TrapCode::DropSetWithWaiters);
    CHECK(harness.scheduler().tick() == TickOutcome::Idle);
    second.setPendingEvent([] { return Event { .code = EventCode::StreamRead, .p1 = 2, .p2 = 5 }; });
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    REQUIRE(outcome.has_value());
    CHECK(*outcome == Event { .code = EventCode::StreamRead, .p1 = 2, .p2 = 5 });
    CHECK(set.waiting() == 0);
    CHECK(set.drop().has_value());
}

TEST_CASE("Waitables.setWaitNeverDeliversTheCancellation")
{
    // `waitable-set.wait` is a built-in: it blocks not cancellable (definitions.py's WaitableSet.wait;
    // Wasmtime's waitable-set.wait filters Cancelled out). A cancellation pending before the wait neither
    // ends it nor is delivered: the wait suspends (D9) and takes the member's event.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto set = WaitableSet {};
    auto member = TestWaitable {};
    member.join(&set);
    member.setPendingEvent([] { return Event { .code = EventCode::Subtask, .p1 = 1, .p2 = 2 }; });
    auto outcome = WaitOutcome {};
    auto& thread = harness.thread(waiting(outcome, [&](Thread& self) { return set.wait(self); }));
    auto& task = thread.task();
    task.markStarted();
    task.markPendingCancel();
    REQUIRE(harness.scheduler().resume(thread));
    CHECK_FALSE(outcome.has_value());
    CHECK(thread.cancellable() == Cancellable::No);
    CHECK(set.waiting() == 1);
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    REQUIRE(outcome.has_value());
    CHECK(*outcome == Event { .code = EventCode::Subtask, .p1 = 1, .p2 = 2 });
    CHECK(task.state() == Task::State::PendingCancel);
    CHECK(set.waiting() == 0);
}

TEST_CASE("Waitables.waitFromCallbackIsCancellableWhileItWaits")
{
    // A callback's WAIT is the one wait a cancellation may wake (definitions.py: the callback loop sets
    // `thread.cancellable` around its YIELD and WAIT only).
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto budget = HandleBudget { 16 };
    auto instance = ComponentInstanceState { budget, 16, 4, CanBlock::Yes };
    auto set = WaitableSet {};
    auto member = TestWaitable {};
    member.join(&set);
    auto outcome = WaitOutcome {};
    auto afterwards = Cancellable::Yes;
    auto& thread = harness.thread(waiting(outcome, [&](Thread& self) {
        auto event = set.waitFromCallback(self, instance);
        afterwards = self.cancellable();
        return event;
    }));
    REQUIRE(harness.scheduler().resume(thread));
    CHECK(thread.cancellable() == Cancellable::Yes);
    member.setPendingEvent([] { return Event { .code = EventCode::Subtask, .p1 = 1, .p2 = 2 }; });
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    REQUIRE(outcome.has_value());
    CHECK(*outcome == Event { .code = EventCode::Subtask, .p1 = 1, .p2 = 2 });
    CHECK(afterwards == Cancellable::No);
}

TEST_CASE("Waitables.waitFromCallbackWaitsForTheExclusiveLock")
{
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto budget = HandleBudget { 16 };
    auto instance = ComponentInstanceState { budget, 16, 4, CanBlock::Yes };
    auto set = WaitableSet {};
    auto member = TestWaitable {};
    member.join(&set);
    auto outcome = WaitOutcome {};
    auto& thread =
        harness.thread(waiting(outcome, [&](Thread& self) { return set.waitFromCallback(self, instance); }));
    auto& holder = harness.thread([](Thread&) -> std::expected<void, CallError> { return {}; });
    REQUIRE(harness.scheduler().resume(thread));
    CHECK(set.waiting() == 1);
    instance.exclusiveThread = &holder;
    member.setPendingEvent([] { return Event { .code = EventCode::Subtask, .p1 = 1, .p2 = 2 }; });
    // An event, but the lock is held.
    CHECK(harness.scheduler().tick() == TickOutcome::Idle);
    instance.exclusiveThread = nullptr;
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    REQUIRE(outcome.has_value());
    CHECK(*outcome == Event { .code = EventCode::Subtask, .p1 = 1, .p2 = 2 });
    CHECK(set.waiting() == 0);
}

TEST_CASE("Waitables.waitFromCallbackDeliversAPendingCancel")
{
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto budget = HandleBudget { 16 };
    auto instance = ComponentInstanceState { budget, 16, 4, CanBlock::Yes };
    auto set = WaitableSet {};
    auto member = TestWaitable {};
    member.join(&set);
    member.setPendingEvent([] { return Event { .code = EventCode::Subtask, .p1 = 1, .p2 = 2 }; });
    auto outcome = WaitOutcome {};
    auto& thread =
        harness.thread(waiting(outcome, [&](Thread& self) { return set.waitFromCallback(self, instance); }));
    auto& task = thread.task();
    task.markStarted();
    REQUIRE(harness.scheduler().resume(thread));
    task.markPendingCancel();
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    // The cancel goes first; the member's event stays for the next wait.
    REQUIRE(outcome.has_value());
    CHECK(*outcome == Event { .code = EventCode::TaskCancelled, .p1 = 0, .p2 = 0 });
    CHECK(task.state() == Task::State::CancelDelivered);
    CHECK(member.hasPendingEvent());
}

TEST_CASE("Waitables.unwoundWaitsEndTheirScopes")
{
    isoline::fiber::testing::requireFiberBackends();
    auto set = WaitableSet {};
    auto waitable = TestWaitable {};
    auto syncOutcome = WaitOutcome {};
    auto setOutcome = WaitOutcome {};
    {
        auto harness = SchedulerHarness {};
        auto& syncWaiter = harness.thread(
            waiting(syncOutcome, [&](Thread& self) { return waitable.waitForPendingEvent(self); }));
        auto& setWaiter = harness.thread(waiting(setOutcome, [&](Thread& self) { return set.wait(self); }));
        REQUIRE(harness.scheduler().resume(syncWaiter));
        REQUIRE(harness.scheduler().resume(setWaiter));
        CHECK(waitable.syncWaiter() == SyncWaiter::Waiting);
        CHECK(set.waiting() == 1);
        harness.scheduler().unwindAll();
    }
    REQUIRE(syncOutcome.has_value());
    CHECK(syncOutcome->error().code == TrapCode::Unwound);
    REQUIRE(setOutcome.has_value());
    CHECK(setOutcome->error().code == TrapCode::Unwound);
    CHECK(waitable.syncWaiter() == SyncWaiter::None);
    CHECK(set.waiting() == 0);
}

TEST_CASE("Waitables.subtaskKeepsItsCancellation")
{
    auto subtask = Subtask {};
    CHECK_FALSE(subtask.onCancel().has_value());
    CHECK_FALSE(subtask.cancellationRequested());
    subtask.bindCancel(CancelHandle { .task = TaskId { 7 } });
    CHECK(subtask.onCancel() == CancelHandle { .task = TaskId { 7 } });
    subtask.markCancellationRequested();
    CHECK(subtask.cancellationRequested());
}

TEST_CASE("Threads.startAsksTheCaller")
{
    auto caller = FakeCaller {};
    auto tasks = TaskTable {};
    auto& task = tasks.begin(0, TaskExclusivity::Exclusive, caller);
    CHECK(task.state() == Task::State::Initial);
    auto const arguments = task.start();
    REQUIRE(arguments.has_value());
    CHECK(std::holds_alternative<Values>(*arguments));
    CHECK(caller.started == 1);
    CHECK(task.state() == Task::State::Started);
    tasks.end(task.id());
}

TEST_CASE("Threads.returnResultResolvesTheCallerOnce")
{
    auto caller = FakeCaller {};
    auto tasks = TaskTable {};
    auto& task = tasks.begin(0, TaskExclusivity::Exclusive, caller);
    REQUIRE(task.start());
    task.borrowCount = 1;
    auto const outstanding = task.returnResult(caller.results());
    REQUIRE_FALSE(outstanding.has_value());
    CHECK(std::get<Trap>(outstanding.error()).code == TrapCode::BorrowOutstanding);
    CHECK(task.state() == Task::State::Started);
    CHECK(caller.resolutions.empty());
    task.borrowCount = 0;
    REQUIRE(task.returnResult(caller.results()));
    CHECK(task.state() == Task::State::Resolved);
    auto const again = task.returnResult(caller.results());
    REQUIRE_FALSE(again.has_value());
    CHECK(std::get<Trap>(again.error()).code == TrapCode::TaskResolved);
    CHECK(caller.resolutions == std::vector { Resolution::Returned });
    tasks.end(task.id());
}

TEST_CASE("Threads.cancelNeedsADeliveredCancel")
{
    auto caller = FakeCaller {};
    auto tasks = TaskTable {};
    auto& task = tasks.begin(0, TaskExclusivity::Exclusive, caller);
    REQUIRE(task.start());
    auto const early = task.cancel();
    REQUIRE_FALSE(early.has_value());
    CHECK(std::get<Trap>(early.error()).code == TrapCode::TaskNotCancelled);
    CHECK_FALSE(task.hasPendingCancel());
    task.markPendingCancel();
    CHECK(task.hasPendingCancel());
    // Pending is not yet delivered.
    CHECK(std::get<Trap>(task.cancel().error()).code == TrapCode::TaskNotCancelled);
    CHECK(task.deliverPendingCancel() == CancelDelivery::Delivered);
    CHECK(task.deliverPendingCancel() == CancelDelivery::NonePending);
    CHECK(task.state() == Task::State::CancelDelivered);
    REQUIRE(task.cancel());
    CHECK(task.state() == Task::State::Resolved);
    CHECK(caller.resolutions == std::vector { Resolution::Cancelled });
    CHECK(std::get<Trap>(task.cancel().error()).code == TrapCode::TaskNotCancelled);
    tasks.end(task.id());
}
