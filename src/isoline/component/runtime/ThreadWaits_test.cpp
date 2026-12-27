// SPDX-License-Identifier: Apache-2.0
// The waits that take a thread (Waitable::waitForPendingEvent and WaitableSet::wait) and a task's
// start, return and cancel through its ITaskCaller.
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/Limits.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/GuestThreads.hpp>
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
using isoline::component::runtime::Always;
using isoline::component::runtime::CallError;
using isoline::component::runtime::CancelDelivery;
using isoline::component::runtime::CancelHandle;
using isoline::component::runtime::Cancellable;
using isoline::component::runtime::Event;
using isoline::component::runtime::EventCode;
using isoline::component::runtime::GuestWait;
using isoline::component::runtime::ITaskCaller;
using isoline::component::runtime::PassedValues;
using isoline::component::runtime::ReadyPredicate;
using isoline::component::runtime::Seatless;
using isoline::component::runtime::Subtask;
using isoline::component::runtime::SubtaskResolved;
using isoline::component::runtime::SyncWaiter;
using isoline::component::runtime::Task;
using isoline::component::runtime::TaskExclusivity;
using isoline::component::runtime::TaskId;
using isoline::component::runtime::TaskResolved;
using isoline::component::runtime::TaskTable;
using isoline::component::runtime::Thread;
using isoline::component::runtime::ThreadBody;
using isoline::component::runtime::ThreadState;
using isoline::component::runtime::TickOutcome;
using isoline::component::runtime::Waitable;
using isoline::component::runtime::WaitableHasEvent;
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
    void callBegun(CancelHandle /*handle*/) noexcept override {}

    [[nodiscard]] std::expected<PassedValues, CallError> start() override
    {
        ++started;
        auto builder = ValueBuilder { _arena, {}, _budget };
        auto built = builder.finish();
        REQUIRE(built.has_value());
        return PassedValues::withoutOwns(std::move(*built));
    }

    [[nodiscard]] std::expected<void, CallError> resolve(std::optional<PassedValues> results) override
    {
        resolutions.push_back(results.has_value() ? Resolution::Returned : Resolution::Cancelled);
        return {};
    }

    /// An empty result list.
    [[nodiscard]] PassedValues results()
    {
        auto builder = ValueBuilder { _arena, {}, _budget };
        auto built = builder.finish();
        REQUIRE(built.has_value());
        return PassedValues::withoutOwns(std::move(*built));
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
    CHECK(set.drop().error().code == TrapCode::DropSetWithMembers);
    CHECK(harness.scheduler().tick() == TickOutcome::Idle);
    second.setPendingEvent([] { return Event { .code = EventCode::StreamRead, .p1 = 2, .p2 = 5 }; });
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    REQUIRE(outcome.has_value());
    CHECK(*outcome == Event { .code = EventCode::StreamRead, .p1 = 2, .p2 = 5 });
    CHECK(set.waiting() == 0);
    first.join(nullptr);
    second.join(nullptr);
    CHECK(set.drop().has_value());
}

TEST_CASE("Waitables.setWaitNeverDeliversTheCancellation")
{
    // `waitable-set.wait` is a built-in: it blocks not cancellable (definitions.py's WaitableSet.wait;
    // Wasmtime's waitable-set.wait filters Cancelled out). A cancellation pending before the wait neither
    // ends it nor is delivered: the wait suspends and takes the member's event when it comes.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto set = WaitableSet {};
    auto member = TestWaitable {};
    member.join(&set);
    auto outcome = WaitOutcome {};
    auto& thread = harness.thread(waiting(outcome, [&](Thread& self) { return set.wait(self); }));
    auto& task = thread.task();
    task.markStarted();
    task.markPendingCancel();
    REQUIRE(harness.scheduler().resume(thread));
    CHECK_FALSE(outcome.has_value());
    CHECK(thread.cancellable() == Cancellable::No);
    CHECK(set.waiting() == 1);
    CHECK(harness.scheduler().tick() == TickOutcome::Idle);
    member.setPendingEvent([] { return Event { .code = EventCode::Subtask, .p1 = 1, .p2 = 2 }; });
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    REQUIRE(outcome.has_value());
    CHECK(*outcome == Event { .code = EventCode::Subtask, .p1 = 1, .p2 = 2 });
    CHECK(task.state() == Task::State::PendingCancel);
    CHECK(set.waiting() == 0);
}

TEST_CASE("Waitables.setWaitTakesAPendingEventAtOnce")
{
    // D9's one early return: with an event pending already, `waitable-set.wait` takes it without suspending,
    // as Wasmtime 51's waitable_check does (the reference suite's async/big-interleaving-test asserts it:
    // a stackful callee whose wait finds its event returns RETURNED to an async lower).
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto set = WaitableSet {};
    auto member = TestWaitable {};
    member.join(&set);
    member.setPendingEvent([] { return Event { .code = EventCode::StreamWrite, .p1 = 4, .p2 = 0x40 }; });
    auto outcome = WaitOutcome {};
    auto& thread = harness.thread(waiting(outcome, [&](Thread& self) { return set.wait(self); }));
    REQUIRE(harness.scheduler().resume(thread));
    REQUIRE(outcome.has_value());
    CHECK(*outcome == Event { .code = EventCode::StreamWrite, .p1 = 4, .p2 = 0x40 });
    CHECK(set.waiting() == 0);
    CHECK(harness.scheduler().liveThreads() == 0);
    member.join(nullptr);
}

TEST_CASE("Waitables.setWaitTakesAPendingEventBeforeTheCancellation")
{
    // The early return comes before anything else: with an event and a cancellation both pending when the
    // wait starts, the wait returns the event, and the cancellation stays pending (Wasmtime 51's
    // waitable_check breaks on a ready event before it looks at the task's cancellation).
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto set = WaitableSet {};
    auto member = TestWaitable {};
    member.join(&set);
    member.setPendingEvent([] { return Event { .code = EventCode::Subtask, .p1 = 5, .p2 = 1 }; });
    auto outcome = WaitOutcome {};
    auto& thread = harness.thread(waiting(outcome, [&](Thread& self) { return set.wait(self); }));
    auto& task = thread.task();
    task.markStarted();
    task.markPendingCancel();
    REQUIRE(harness.scheduler().resume(thread));
    REQUIRE(outcome.has_value());
    CHECK(*outcome == Event { .code = EventCode::Subtask, .p1 = 5, .p2 = 1 });
    CHECK(task.state() == Task::State::PendingCancel);
    CHECK(task.hasPendingCancel());
    CHECK(set.waiting() == 0);
    CHECK(harness.scheduler().liveThreads() == 0);
    member.join(nullptr);
}

TEST_CASE("Waitables.setWaitOnAThreadThatCannotBlockTakesAPendingEvent")
{
    // A seatless thread (a call on its caller's stack) may not block, but a wait that finds its event
    // pending does not block: it returns the event, as Wasmtime 51's waitable_check does before it asks
    // whether the task may suspend. Without an event the same wait traps BlockSync.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto& borrowed = harness.tasks().begin(0, TaskExclusivity::Exclusive);
    auto seatless = std::optional<Thread> {};
    seatless.emplace(harness.scheduler(), borrowed, ThreadBody { std::in_place_type<Seatless> });
    auto set = WaitableSet {};
    auto member = TestWaitable {};
    member.join(&set);
    auto const empty = set.wait(*seatless);
    REQUIRE_FALSE(empty.has_value());
    CHECK(empty.error().code == TrapCode::BlockSync);
    CHECK(set.waiting() == 0);
    member.setPendingEvent([] { return Event { .code = EventCode::StreamRead, .p1 = 2, .p2 = 0x10 }; });
    auto const taken = set.wait(*seatless);
    REQUIRE(taken.has_value());
    CHECK(*taken == Event { .code = EventCode::StreamRead, .p1 = 2, .p2 = 0x10 });
    CHECK(set.waiting() == 0);
    member.join(nullptr);
    seatless.reset();
    harness.tasks().end(borrowed.id());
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
    subtask.bindCancel(CancelHandle { .callee = TaskId { 7 } });
    CHECK(subtask.onCancel() == CancelHandle { .callee = TaskId { 7 } });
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
    CHECK(arguments->values().rootCount() == 0);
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

TEST_CASE("Threads.whatAThreadWaitsForIsNamed")
{
    // Whatever a thread may wait for: a debugger names it, and asks no thread that could go on at once.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto const waitsFor = [&](ReadyPredicate const& ready) {
        auto& thread = harness.thread([ready](Thread& self) -> std::expected<void, CallError> {
            std::ignore = self.waitUntil(ready, Cancellable::No);
            return {};
        });
        REQUIRE(harness.scheduler().resume(thread));
        REQUIRE(thread.state() == ThreadState::Waiting);
        return thread.waitsFor();
    };
    auto const waitable = TestWaitable {};
    auto const subtask = Subtask {};
    auto const task = harness.tasks().begin(0, TaskExclusivity::Shared).id();
    CHECK(waitsFor(Always {}) == GuestWait::Turn);
    CHECK(waitsFor(WaitableHasEvent { .waitable = &waitable }) == GuestWait::Event);
    CHECK(waitsFor(SubtaskResolved { .subtask = &subtask }) == GuestWait::Call);
    CHECK(waitsFor(TaskResolved { .tasks = &harness.tasks(), .task = task }) == GuestWait::Call);
    harness.scheduler().unwindAll();
}
