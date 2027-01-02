// SPDX-License-Identifier: Apache-2.0
#include <core/Assert.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/component/runtime/testing/SchedulerFixtures.hpp>
#include <isoline/fiber/Fiber.hpp>
#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberBackendChoice.hpp>
#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/FiberStackAllocator.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/testing/ReportedContractChecks.hpp>

using isoline::component::canonical::Trap;
using isoline::component::canonical::TrapCode;
using isoline::component::runtime::Always;
using isoline::component::runtime::CallError;
using isoline::component::runtime::Cancellable;
using isoline::component::runtime::Park;
using isoline::component::runtime::SchedulingOrder;
using isoline::component::runtime::Seatless;
using isoline::component::runtime::Subtask;
using isoline::component::runtime::SubtaskResolved;
using isoline::component::runtime::Task;
using isoline::component::runtime::TaskExclusivity;
using isoline::component::runtime::Thread;
using isoline::component::runtime::ThreadBody;
using isoline::component::runtime::ThreadEntry;
using isoline::component::runtime::ThreadIndexTable;
using isoline::component::runtime::ThreadState;
using isoline::component::runtime::ThreadStep;
using isoline::component::runtime::TickOutcome;
using isoline::component::runtime::WaitOutcome;

using isoline::component::runtime::testing::outcomeOf;
using isoline::component::runtime::testing::SchedulerHarness;
using isoline::component::runtime::testing::SchedulerHarnessOptions;
using isoline::component::runtime::testing::TestReserveBytes;
using isoline::runtime::testing::ReportedContractChecks;

TEST_CASE("Scheduler.resumerChainIsALoop")
{
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto order = std::vector<int> {};
    auto t3Exited = false;
    Thread* t2 = nullptr;
    Thread* t3 = nullptr;
    auto& t1 = harness.thread([&](Thread& self) {
        order.push_back(1);
        return outcomeOf(self.suspendThenResume(*t2, Cancellable::No));
    });
    t2 = &harness.thread([&](Thread& self) {
        order.push_back(2);
        return outcomeOf(self.suspendThenResume(*t3, Cancellable::No));
    });
    t3 = &harness.thread([&](Thread&) -> std::expected<void, CallError> {
        order.push_back(3);
        t3Exited = true;
        return {};
    });
    REQUIRE(harness.scheduler().resume(t1));
    CHECK(order == std::vector { 1, 2, 3 });
    CHECK(t1.state() == ThreadState::Suspended);
    CHECK(t2->state() == ThreadState::Suspended);
    CHECK(t3Exited);
    CHECK(harness.scheduler().liveThreads() == 2); // t3 was released as it exited
    CHECK(harness.switcher().maxDepth() <= 1);     // the resumer's loop, never one host frame per hop
    CHECK(harness.scheduler().currentThread() == nullptr);
}

TEST_CASE("Scheduler.tickIsFifo")
{
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto ran = std::vector<int> {};
    auto threads = std::vector<Thread*> {};
    for (auto const i: { 0, 1, 2 })
        threads.push_back(&harness.thread([&ran, i](Thread& self) -> std::expected<void, CallError> {
            if (auto yielded = self.yield(Cancellable::No); !yielded)
                return outcomeOf(std::move(yielded));
            ran.push_back(i);
            return {};
        }));
    for (auto const i: { 2, 0, 1 })
        REQUIRE(harness.scheduler().resume(*threads[static_cast<std::size_t>(i)]));
    CHECK(ran.empty());
    for ([[maybe_unused]] auto const tick: { 0, 1, 2 })
        CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    CHECK(ran == std::vector { 2, 0, 1 });
    CHECK(harness.scheduler().tick() == TickOutcome::Idle);
    CHECK(harness.scheduler().liveThreads() == 0);
}

TEST_CASE("Scheduler.waitUntilNeverReturnsEarly")
{
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto returned = false;
    auto& thread = harness.thread([&](Thread& self) -> std::expected<void, CallError> {
        if (auto waited = self.waitUntil(Always {}, Cancellable::No); !waited)
            return outcomeOf(std::move(waited));
        returned = true;
        return {};
    });
    REQUIRE(harness.scheduler().resume(thread));
    // Ready at once, yet it suspended (D9).
    CHECK_FALSE(returned);
    CHECK(thread.state() == ThreadState::Waiting);
    CHECK(thread.ready());
    CHECK(harness.scheduler().firstReady(std::nullopt) == &thread);
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    CHECK(returned);
}

TEST_CASE("Scheduler.threadCapTraps")
{
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness { SchedulerHarnessOptions { .maxThreads = 1 } };
    std::ignore = harness.thread([](Thread&) -> std::expected<void, CallError> { return {}; });
    auto const charged = harness.budget().charged();
    auto const tasks = harness.tasks().size();
    auto& task = harness.tasks().begin(0, TaskExclusivity::Shared);
    auto const refused =
        harness.scheduler().createThread(task, [](Thread&) -> std::expected<void, CallError> { return {}; });
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == TrapCode::Threads);
    // A refusal leaks nothing: no stack charged, no thread kept.
    CHECK(harness.budget().charged() == charged);
    CHECK(harness.scheduler().liveThreads() == 1);
    harness.tasks().end(task.id());
    CHECK(harness.tasks().size() == tasks);
}

TEST_CASE("Scheduler.threadCapRefusalLeaksNothing")
{
    isoline::fiber::testing::requireFiberBackends();
    /// A refusal: the caps it meets, and the trap.
    struct Refusal
    {
        uint32_t maxThreads = 0;           ///< The thread cap.
        uint64_t budgetBytes = 0;          ///< The stack budget.
        TrapCode trap = TrapCode::Threads; ///< What the refusal traps.
    };
    // Two live threads: the thread cap, or a stack budget the pool cannot serve from.
    auto const refusal = GENERATE(
        Refusal { .maxThreads = 2, .budgetBytes = 4 * TestReserveBytes, .trap = TrapCode::Threads },
        Refusal { .maxThreads = 3, .budgetBytes = 2 * TestReserveBytes, .trap = TrapCode::FiberStackBytes });
    auto harness = SchedulerHarness { SchedulerHarnessOptions { .maxThreads = refusal.maxThreads,
                                                                .budgetBytes = refusal.budgetBytes } };
    auto const block = [](Thread& self) -> std::expected<void, CallError> {
        return outcomeOf(self.suspend(Cancellable::No));
    };
    // One thread exits first, so that its stack is pooled, and the next takes it back.
    auto& exited = harness.thread([](Thread&) -> std::expected<void, CallError> { return {}; });
    REQUIRE(harness.scheduler().resume(exited));
    REQUIRE(harness.pool().pooled() == 1);
    auto& first = harness.thread(block);
    auto& second = harness.thread(block);
    REQUIRE(harness.pool().pooled() == 0);
    // Their instance's thread table, as their entries register them.
    auto threads = ThreadIndexTable { refusal.maxThreads };
    REQUIRE(threads.add(first));
    REQUIRE(threads.add(second));

    auto const charged = harness.budget().charged();
    auto const tasks = harness.tasks().size();
    auto& task = harness.tasks().begin(0, TaskExclusivity::Shared);
    auto const refused = harness.scheduler().createThread(task, block);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == refusal.trap);
    harness.tasks().end(task.id());
    // Nothing leaked: no stack charged, mapped or pooled, no thread kept, registered or recorded.
    CHECK(harness.budget().charged() == charged);
    CHECK(harness.pool().pooled() == 0);
    CHECK(harness.scheduler().liveThreads() == 2);
    CHECK(threads.size() == 2);
    CHECK(harness.tasks().size() == tasks);
    threads.remove(first);
    threads.remove(second);
}

TEST_CASE("Scheduler.seededRandomOrderIsReproducible")
{
    isoline::fiber::testing::requireFiberBackends();
    static constexpr auto ThreadCount = 6;
    // The order @p order's ticks resume six threads that yielded in order 0..5.
    auto const ticked = [](SchedulingOrder order, uint64_t seed) {
        auto harness = SchedulerHarness { SchedulerHarnessOptions { .order = order, .seed = seed } };
        auto ran = std::vector<int> {};
        for (auto const i: std::views::iota(0, ThreadCount))
        {
            auto& thread = harness.thread([&ran, i](Thread& self) -> std::expected<void, CallError> {
                if (auto yielded = self.yield(Cancellable::No); !yielded)
                    return outcomeOf(std::move(yielded));
                ran.push_back(i);
                return {};
            });
            REQUIRE(harness.scheduler().resume(thread));
        }
        auto ticks = 0;
        while (harness.scheduler().tick() == TickOutcome::Ran)
            ++ticks;
        CHECK(ticks == ThreadCount);
        CHECK(harness.scheduler().liveThreads() == 0);
        return ran;
    };
    auto const fifo = std::vector { 0, 1, 2, 3, 4, 5 };
    CHECK(ticked(SchedulingOrder::Fifo, 0) == fifo);
    auto differs = false;
    for (auto const seed: std::views::iota(uint64_t { 1 }, uint64_t { 9 }))
    {
        auto const once = ticked(SchedulingOrder::SeededRandom, seed);
        // The same seed, the same order: every thread, once each.
        CHECK(ticked(SchedulingOrder::SeededRandom, seed) == once);
        auto sorted = once;
        std::ranges::sort(sorted);
        CHECK(sorted == fifo);
        differs = differs || once != fifo;
    }
    CHECK(differs);
}

TEST_CASE("Scheduler.hostReserveIsChargedAndReleased")
{
    isoline::fiber::testing::requireFiberBackends();
    // No pool: an exited thread's stack goes straight back to the system, and its charge with it.
    auto harness =
        SchedulerHarness { SchedulerHarnessOptions { .pool = { .capacity = 0, .residentLimit = 0 } } };
    auto const baseline = harness.budget().charged();
    auto& thread = harness.thread([](Thread&) -> std::expected<void, CallError> { return {}; });
    CHECK(harness.budget().charged() == baseline + TestReserveBytes);
    REQUIRE(harness.scheduler().resume(thread));
    CHECK(harness.scheduler().liveThreads() == 0);
    CHECK(harness.budget().charged() == baseline);
}

TEST_CASE("Scheduler.unwindAllUnwindsBlockedThreads")
{
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto unwound = std::vector<TrapCode> {};
    auto block = [&](Thread& self) -> std::expected<void, CallError> {
        auto suspended = self.suspend(Cancellable::No);
        if (!suspended)
            unwound.push_back(suspended.error().code);
        // A thread that blocks again while the store unwinds is not suspended again.
        auto again = self.yield(Cancellable::No);
        if (!again)
            unwound.push_back(again.error().code);
        return outcomeOf(std::move(again));
    };
    auto& first = harness.thread(block);
    std::ignore = harness.thread(block); // never started: released without running
    REQUIRE(harness.scheduler().resume(first));
    harness.scheduler().unwindAll();
    CHECK(unwound == std::vector { TrapCode::Unwound, TrapCode::Unwound });
    CHECK(harness.scheduler().liveThreads() == 0);
    // The unwound threads' slots are gone with them.
    CHECK(harness.switcher().contextSlots() == nullptr);
}

TEST_CASE("Scheduler.instanceLoopRunsOnlyThreadsThatEntered")
{
    // definitions.py's sync-callee loop picks from inst.threads (2122-2125): a ready thread of the instance
    // that entered it (it has an index there) runs; one still waiting to enter has none and never runs, so
    // with only that one ready the loop traps BlockSync.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto threads = ThreadIndexTable { 4 };
    auto ran = std::vector<int> {};
    auto resolvedBy = Subtask {};
    // First in the waiting list, so a pick by order alone would take it.
    auto& entering = harness.thread([&](Thread& self) -> std::expected<void, CallError> {
        if (auto yielded = self.yield(Cancellable::No); !yielded)
            return outcomeOf(std::move(yielded));
        ran.push_back(1);
        return {};
    });
    auto& entered = harness.thread([&](Thread& self) -> std::expected<void, CallError> {
        if (auto yielded = self.yield(Cancellable::No); !yielded)
            return outcomeOf(std::move(yielded));
        ran.push_back(2);
        threads.remove(self);
        resolvedBy.resolve(Subtask::State::Returned, {});
        return {};
    });
    REQUIRE(threads.add(entered).has_value());
    REQUIRE(harness.scheduler().resume(entering).has_value());
    REQUIRE(harness.scheduler().resume(entered).has_value());
    CHECK(harness.scheduler().firstReady(0) == &entered);
    REQUIRE(harness.scheduler().runInstanceUntil(0, SubtaskResolved { .subtask = &resolvedBy }).has_value());
    CHECK(ran == std::vector { 2 });
    auto const never = Subtask {};
    auto const blocked = harness.scheduler().runInstanceUntil(0, SubtaskResolved { .subtask = &never });
    REQUIRE_FALSE(blocked.has_value());
    CHECK(std::get<Trap>(blocked.error()).code == TrapCode::BlockSync);
    CHECK(ran == std::vector { 2 });
    CHECK(entering.state() == ThreadState::Waiting);
}

TEST_CASE("Scheduler.errorOfAnExitedThreadIsTheResumesOutcome")
{
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto& thread = harness.thread([](Thread&) -> std::expected<void, CallError> {
        return std::unexpected { CallError {
            isoline::component::canonical::trapOf(TrapCode::TaskResolved) } };
    });
    auto const outcome = harness.scheduler().resume(thread);
    REQUIRE_FALSE(outcome.has_value());
    CHECK(std::get<Trap>(outcome.error()).code == TrapCode::TaskResolved);
    CHECK(harness.scheduler().liveThreads() == 0);
}

namespace
{
/// What @p run throws.
/// @param run What to run.
/// @return The message of the std::runtime_error it throws; empty when it throws none.
[[nodiscard]] std::string thrownBy(std::function<void()> const& run)
{
    try
    {
        run();
    }
    catch (std::runtime_error const& error)
    {
        return error.what();
    }
    return {};
}
} // namespace

TEST_CASE("Scheduler.exceptionEscapingAThreadIsRethrownOnItsResumer")
{
    // #240 item 4: what a thread's entry throws is caught on its fiber, carried across the switch and
    // rethrown by the resume or tick that ran it, never std::terminate; the thread is released.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto& atOnce = harness.thread(
        [](Thread&) -> std::expected<void, CallError> { throw std::runtime_error { "at once" }; });
    CHECK(thrownBy([&] { std::ignore = harness.scheduler().resume(atOnce); }) == "at once");
    CHECK(harness.scheduler().liveThreads() == 0);
    // An escaped exception publishes the return to the host too: the slots left behind would dangle.
    CHECK(harness.switcher().contextSlots() == nullptr);
    auto& later = harness.thread([](Thread& self) -> std::expected<void, CallError> {
        if (auto yielded = self.yield(Cancellable::No); !yielded)
            return outcomeOf(std::move(yielded));
        throw std::runtime_error { "later" };
    });
    REQUIRE(harness.scheduler().resume(later).has_value());
    CHECK(thrownBy([&] { std::ignore = harness.scheduler().tick(); }) == "later");
    CHECK(harness.scheduler().liveThreads() == 0);
    CHECK(harness.switcher().contextSlots() == nullptr);
    CHECK(harness.scheduler().tick() == TickOutcome::Idle);
    // At teardown nobody is left to rethrow it to: unwindAll() drops it.
    auto& atTeardown = harness.thread([](Thread& self) -> std::expected<void, CallError> {
        std::ignore = self.yield(Cancellable::No);
        throw std::runtime_error { "at teardown" };
    });
    REQUIRE(harness.scheduler().resume(atTeardown).has_value());
    harness.scheduler().unwindAll();
    CHECK(harness.scheduler().liveThreads() == 0);
    CHECK(harness.switcher().contextSlots() == nullptr);
}

TEST_CASE("Scheduler.exceptionEscapingAThreadIsRethrownOnAFiberResumer")
{
    // The resumer may be a thread on its own fiber (a sync callee's loop runs there): what the thread it
    // resumed throws is rethrown on that fiber, where its own entry may catch it.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto& thrower = harness.thread(
        [](Thread&) -> std::expected<void, CallError> { throw std::runtime_error { "on a fiber" }; });
    auto caught = std::string {};
    auto& resumer = harness.thread([&](Thread&) -> std::expected<void, CallError> {
        caught = thrownBy([&] { std::ignore = harness.scheduler().resume(thrower); });
        return {};
    });
    REQUIRE(harness.scheduler().resume(resumer).has_value());
    CHECK(caught == "on a fiber");
    CHECK(harness.scheduler().liveThreads() == 0);
    CHECK(harness.scheduler().currentThread() == nullptr);
}

TEST_CASE("Threads.indexTableReusesTheLastFreed")
{
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto const entry = [](Thread&) -> std::expected<void, CallError> {
        return {};
    };
    auto& a = harness.thread(entry);
    auto& b = harness.thread(entry);
    auto& c = harness.thread(entry);
    auto table = ThreadIndexTable { 2 };
    CHECK(table.add(a) == 1U); // slot 0 is reserved
    CHECK(table.add(b) == 2U);
    auto const refused = table.add(c);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == TrapCode::Threads);
    CHECK_FALSE(c.index().has_value());
    CHECK(table.at(0) == nullptr);
    CHECK(table.at(2) == &b);
    table.remove(a);
    table.remove(b);
    CHECK(table.size() == 0);
    CHECK_FALSE(a.index().has_value());
    CHECK(table.add(c) == 2U); // the last freed first
    CHECK(table.add(a) == 1U);
    CHECK(c.index() == 2U);
    table.remove(a);
    table.remove(c);
}

TEST_CASE("Scheduler.releasedThreadLeavesItsTask")
{
    // definitions.py's Task.threads: a task outlives its threads, and a thread released is its no more, so
    // its implicit thread names none rather than the freed record.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto& task = harness.tasks().begin(0, TaskExclusivity::Shared);
    auto made =
        harness.scheduler().createThread(task, [](Thread&) -> std::expected<void, CallError> { return {}; });
    REQUIRE(made.has_value());
    task.bindImplicitThread(made->get());
    CHECK(task.implicitThread() == &made->get());
    REQUIRE(harness.scheduler().resume(made->get()).has_value());
    CHECK(harness.scheduler().liveThreads() == 0);
    CHECK(task.implicitThread() == nullptr);
    harness.tasks().end(task.id());
}

TEST_CASE("Contract.Threads.endingATaskWithALiveThread", "[.contract]")
{
    // A task outlives its threads (Threads.hpp): ending it under a live one is a contract violation. Hidden:
    // CTest runs it alone and expects the report (isoline_component_contract_task_ended_under_its_thread).
    isoline::fiber::testing::requireFiberBackends();
    ReportedContractChecks const checks;
    auto harness = SchedulerHarness {};
    auto& task = harness.tasks().begin(0, TaskExclusivity::Shared);
    auto made =
        harness.scheduler().createThread(task, [](Thread&) -> std::expected<void, CallError> { return {}; });
    REQUIRE(made.has_value());
    harness.tasks().end(task.id());
    std::puts("contract-test: the check let the call through");
    FAIL("a task ended under its live thread without a contract violation");
}

TEST_CASE("Contract.Threads.blockingOffItsFiber", "[.contract]")
{
    // A thread blocks only on its own fiber, checked before anything changes: the report says whether the
    // check found the thread still out of the waiting list. Hidden: CTest runs it alone and expects the
    // report (isoline_component_contract_thread_blocks_off_its_fiber).
    isoline::fiber::testing::requireFiberBackends();
    ReportedContractChecks const checks;
    auto harness = SchedulerHarness {};
    auto& thread = harness.thread([](Thread&) -> std::expected<void, CallError> { return {}; });
    core::setFailHandler(
        [&](std::string_view text, std::string_view message, std::string_view file, int line) {
            auto const untouched = thread.state() == ThreadState::Suspended
                                   && harness.scheduler().firstReady(std::nullopt) == nullptr;
            std::cerr << "contract check failed: [" << file << ':' << line << "] " << message << ' ' << text
                      << (untouched ? " (thread untouched)" : " (thread changed)") << '\n'
                      << std::flush;
            std::_Exit(0);
        });
    std::ignore = thread.waitUntil(Always {}, Cancellable::No);
    std::puts("contract-test: the check let the call through");
    FAIL("a thread blocked off its fiber without a contract violation");
}

TEST_CASE("Scheduler.cancellableBlocksDeliverTheCancellation")
{
    // definitions.py's suspend(cancellable): a block that may not be cancelled leaves a cancellation
    // pending; one that may returns Cancelled on its resume, delivering it, whether it was pending before the
    // block or came while the thread was blocked. A block always suspends (D9), a pending cancellation too.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto outcomes = std::vector<WaitOutcome> {};
    auto record = [&](std::expected<WaitOutcome, Trap> blocked) -> std::expected<void, CallError> {
        if (!blocked)
            return std::unexpected { CallError { std::move(blocked.error()) } };
        outcomes.push_back(*blocked);
        return {};
    };
    auto& first = harness.thread([&](Thread& self) -> std::expected<void, CallError> {
        if (auto kept = record(self.suspend(Cancellable::No)); !kept)
            return kept;
        // Pending already: it still suspends, and its resume delivers it.
        return record(self.yield(Cancellable::Yes));
    });
    auto& firstTask = first.task();
    firstTask.markStarted();
    REQUIRE(harness.scheduler().resume(first).has_value());
    CHECK(first.cancellable() == Cancellable::No);
    firstTask.markPendingCancel();
    REQUIRE(harness.scheduler().resume(first).has_value());
    CHECK(outcomes == std::vector { WaitOutcome::Resumed });
    CHECK(first.state() == ThreadState::Waiting);
    CHECK(firstTask.state() == Task::State::PendingCancel);
    REQUIRE(harness.scheduler().resume(first).has_value());
    CHECK(outcomes == std::vector { WaitOutcome::Resumed, WaitOutcome::Cancelled });
    CHECK(firstTask.state() == Task::State::CancelDelivered);
    CHECK(harness.scheduler().liveThreads() == 0);

    outcomes.clear();
    auto& second = harness.thread([&](Thread& self) { return record(self.suspend(Cancellable::Yes)); });
    auto& secondTask = second.task();
    secondTask.markStarted();
    REQUIRE(harness.scheduler().resume(second).has_value());
    CHECK(second.cancellable() == Cancellable::Yes);
    secondTask.markPendingCancel();
    REQUIRE(harness.scheduler().resume(second).has_value());
    CHECK(outcomes == std::vector { WaitOutcome::Cancelled });
    CHECK(secondTask.state() == Task::State::CancelDelivered);
}

TEST_CASE("Scheduler.taskCountsItsLiveThreads")
{
    // definitions.py's Task.threads: made threads count, released ones no more.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto& task = harness.tasks().begin(0, TaskExclusivity::Shared);
    auto make = [&] {
        auto made =
            harness.scheduler().createThread(task, [](Thread& self) -> std::expected<void, CallError> {
                return outcomeOf(self.suspend(Cancellable::No));
            });
        REQUIRE(made.has_value());
        return &made->get();
    };
    auto* const a = make();
    auto* const b = make();
    CHECK(task.threadCount() == 2);
    REQUIRE(harness.scheduler().resume(*a).has_value());
    REQUIRE(harness.scheduler().resume(*a).has_value());
    CHECK(task.threadCount() == 1);
    REQUIRE(harness.scheduler().resume(*b).has_value());
    REQUIRE(harness.scheduler().resume(*b).has_value());
    CHECK(task.threadCount() == 0);
    harness.tasks().end(task.id());
}

namespace
{

/// What a worker-fiber thread's step returns: parked on @p park, or exited (nullopt).
using StepOutcome = std::expected<std::optional<Park>, CallError>;

/// The stacks @p harness has handed out and not taken back: those charged and not pooled.
[[nodiscard]] uint64_t stacksHeld(SchedulerHarness const& harness)
{
    return (harness.budget().charged() / TestReserveBytes) - harness.pool().pooled();
}

} // namespace

TEST_CASE("Scheduler.parkedWorkerThreadHoldsNoStack")
{
    // D1, reconciliation item 14: each step runs on a worker fiber of its own, given back when it parks.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto& task = harness.tasks().begin(0, TaskExclusivity::Shared);
    auto steps = 0;
    auto held = std::vector<uint64_t> {};
    auto made = harness.scheduler().createWorkerThread(task, [&](Thread&) -> StepOutcome {
        held.push_back(stacksHeld(harness));
        if (++steps == 1)
            return Park { .ready = Always {}, .cancellable = Cancellable::Yes };
        return std::nullopt;
    });
    REQUIRE(made.has_value());
    auto& thread = made->get();
    // Made with no stack.
    CHECK(stacksHeld(harness) == 0);
    REQUIRE(harness.scheduler().resume(thread).has_value());
    CHECK(thread.state() == ThreadState::Waiting);
    CHECK(thread.cancellable() == Cancellable::Yes);
    CHECK(stacksHeld(harness) == 0);
    CHECK(harness.pool().pooled() == 1);
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    CHECK(steps == 2);
    // Each step held one stack, the pooled one taken back for the second.
    CHECK(held == std::vector<uint64_t> { 1, 1 });
    CHECK(harness.budget().charged() == TestReserveBytes);
    CHECK(harness.scheduler().liveThreads() == 0);
    harness.tasks().end(task.id());
}

namespace
{

/// A backend that prepares no fiber: the system call behind it refused.
class RefusingBackend final: public isoline::fiber::IFiberBackend
{
  public:
    [[nodiscard]] isoline::fiber::FiberBackend kind() const noexcept override
    {
        return isoline::fiber::hostFiberBackend();
    }

    [[nodiscard]] std::expected<std::unique_ptr<isoline::fiber::IFiberSwitcher>, isoline::fiber::FiberError>
    prepare(isoline::fiber::FiberStack& /*stack*/,
            isoline::fiber::FiberMain /*main*/,
            void* /*argument*/) noexcept override
    {
        return std::unexpected { isoline::fiber::FiberError::SystemRefused };
    }
};

/// An allocator the system refuses every stack.
class RefusingStacks final: public isoline::fiber::IFiberStackAllocator
{
  public:
    [[nodiscard]] std::expected<isoline::fiber::FiberStack, isoline::fiber::FiberError> allocate(
        isoline::fiber::FiberStackConfig /*config*/) override
    {
        return std::unexpected { isoline::fiber::FiberError::OutOfAddressSpace };
    }

    void release(isoline::fiber::FiberStack /*stack*/) noexcept override {}
};

} // namespace

TEST_CASE("Scheduler.threadTheSystemRefusesLeaksNothing")
{
    // The system's refusal, of the stack or of the fiber on it, is a trap that says what refused; the thread
    // goes, its stack back in the pool with its charge.
    isoline::fiber::testing::requireFiberBackends();
    auto const nothing = [](Thread&) -> std::expected<void, CallError> {
        return {};
    };
    auto const refusalOf = [&](SchedulerHarness& harness) {
        auto& task = harness.tasks().begin(0, TaskExclusivity::Shared);
        auto const made = harness.scheduler().createThread(task, nothing);
        REQUIRE_FALSE(made.has_value());
        CHECK(harness.scheduler().liveThreads() == 0);
        CHECK(task.threadCount() == 0);
        harness.tasks().end(task.id());
        return made.error();
    };

    SECTION("the fiber")
    {
        auto backend = RefusingBackend {};
        auto harness = SchedulerHarness { SchedulerHarnessOptions { .backend = &backend } };
        auto const trap = refusalOf(harness);
        CHECK(trap.code == TrapCode::FiberUnavailable);
        CHECK(trap.message().contains("the fiber backend's system call refused"));
        CHECK(harness.pool().pooled() == 1);
        CHECK(harness.budget().charged() == TestReserveBytes);
    }

    SECTION("the stack")
    {
        auto stacks = RefusingStacks {};
        auto harness = SchedulerHarness { SchedulerHarnessOptions { .stacks = &stacks } };
        auto const trap = refusalOf(harness);
        CHECK(trap.code == TrapCode::FiberUnavailable);
        CHECK(trap.message().contains("the system refused the fiber stack's address space"));
        CHECK(harness.pool().pooled() == 0);
        CHECK(harness.budget().charged() == 0);
    }
}

TEST_CASE("Scheduler.workerThreadRefusedItsFiberIsReleased")
{
    // A worker fiber the budget refuses at a resume is that resume's error; the thread goes, leaking nothing.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness { SchedulerHarnessOptions { .budgetBytes = TestReserveBytes - 1 } };
    auto& task = harness.tasks().begin(0, TaskExclusivity::Shared);
    auto steps = 0;
    auto made = harness.scheduler().createWorkerThread(task, [&](Thread&) -> StepOutcome {
        ++steps;
        return std::nullopt;
    });
    REQUIRE(made.has_value());
    auto const resumed = harness.scheduler().resume(made->get());
    REQUIRE_FALSE(resumed.has_value());
    CHECK(std::get<Trap>(resumed.error()).code == TrapCode::FiberStackBytes);
    CHECK(steps == 0);
    CHECK(harness.scheduler().liveThreads() == 0);
    CHECK(task.threadCount() == 0);
    CHECK(harness.budget().charged() == 0);
    harness.tasks().end(task.id());
}

TEST_CASE("Scheduler.parkedWorkerThreadRefusedItsFiberKeepsTheOthersWaiting")
{
    // A parked worker-fiber thread leaves the waiting list once when a tick resumes it: refused its fiber
    // there, it goes, and the thread waiting behind it still ticks.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness { SchedulerHarnessOptions { .budgetBytes = TestReserveBytes } };
    auto& task = harness.tasks().begin(0, TaskExclusivity::Shared);
    auto steps = 0;
    auto made = harness.scheduler().createWorkerThread(task, [&](Thread&) -> StepOutcome {
        ++steps;
        return Park { .ready = Always {}, .cancellable = Cancellable::No };
    });
    REQUIRE(made.has_value());
    REQUIRE(harness.scheduler().resume(made->get()).has_value());
    auto yielded = false;
    auto& other = harness.thread([&](Thread& self) -> std::expected<void, CallError> {
        if (auto waited = self.yield(Cancellable::No); !waited)
            return outcomeOf(std::move(waited));
        yielded = true;
        return {};
    });
    // The other holds the budget's one stack while it waits behind the parked one.
    REQUIRE(harness.scheduler().resume(other).has_value());
    auto const refused = harness.scheduler().tick();
    REQUIRE_FALSE(refused.has_value());
    CHECK(std::get<Trap>(refused.error()).code == TrapCode::FiberStackBytes);
    CHECK(steps == 1);
    CHECK(harness.scheduler().liveThreads() == 1);
    CHECK(harness.scheduler().firstReady(std::nullopt) == &other);
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    CHECK(yielded);
    CHECK(harness.scheduler().liveThreads() == 0);
    harness.tasks().end(task.id());
}

TEST_CASE("Scheduler.workerThreadCapTraps")
{
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness { SchedulerHarnessOptions { .maxThreads = 1 } };
    std::ignore = harness.thread([](Thread&) -> std::expected<void, CallError> { return {}; });
    auto& task = harness.tasks().begin(0, TaskExclusivity::Shared);
    auto const refused =
        harness.scheduler().createWorkerThread(task, [](Thread&) -> StepOutcome { return std::nullopt; });
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == TrapCode::Threads);
    CHECK(harness.scheduler().liveThreads() == 1);
    CHECK(task.threadCount() == 0);
    harness.tasks().end(task.id());
}

TEST_CASE("Scheduler.unwindReleasesParkedWorkerThread")
{
    // A parked worker-fiber thread has no frames to unwind: unwindAll() releases it, its step not run again.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto const never = isoline::component::runtime::Subtask {};
    auto& task = harness.tasks().begin(0, TaskExclusivity::Shared);
    auto steps = 0;
    auto made = harness.scheduler().createWorkerThread(task, [&](Thread&) -> StepOutcome {
        ++steps;
        return Park { .ready = SubtaskResolved { .subtask = &never }, .cancellable = Cancellable::No };
    });
    REQUIRE(made.has_value());
    REQUIRE(harness.scheduler().resume(made->get()).has_value());
    CHECK(harness.scheduler().tick() == TickOutcome::Idle);
    harness.scheduler().unwindAll();
    CHECK(steps == 1);
    CHECK(harness.scheduler().liveThreads() == 0);
    CHECK(stacksHeld(harness) == 0);
    harness.tasks().end(task.id());
}

TEST_CASE("Scheduler.stagedThreadTakesItsStackWhenStarted")
{
    // #246: a staged thread waits with no fiber; the tick that starts it gives it one, which it keeps for
    // life, through its own waits, as a stackful thread does.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto& task = harness.tasks().begin(0, TaskExclusivity::Shared);
    auto held = std::vector<uint64_t> {};
    auto made = harness.scheduler().createStagedThread(
        task,
        [&](Thread& self) -> std::expected<void, CallError> {
            held.push_back(stacksHeld(harness));
            if (auto waited = self.yield(Cancellable::No); !waited)
                return outcomeOf(std::move(waited));
            held.push_back(stacksHeld(harness));
            return {};
        },
        Always {});
    REQUIRE(made.has_value());
    auto& thread = made->get();
    CHECK(thread.state() == ThreadState::Waiting);
    CHECK_FALSE(thread.hasFiber());
    CHECK(stacksHeld(harness) == 0);
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    // Started, it keeps its stack through its yield.
    CHECK(thread.state() == ThreadState::Waiting);
    CHECK(thread.hasFiber());
    CHECK(stacksHeld(harness) == 1);
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    CHECK(held == std::vector<uint64_t> { 1, 1 });
    CHECK(harness.scheduler().liveThreads() == 0);
    CHECK(stacksHeld(harness) == 0);
    harness.tasks().end(task.id());
}

TEST_CASE("Scheduler.stagedThreadReleasedUnstartedRunsNothing")
{
    // #246: a staged thread released before it starts (a cancelled call, releaseFiberless(), or the store's
    // unwind) never runs and never takes a stack; the cap counts it while it lives.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness { SchedulerHarnessOptions { .maxThreads = 2 } };
    auto const never = isoline::component::runtime::Subtask {};
    auto& task = harness.tasks().begin(0, TaskExclusivity::Shared);
    auto runs = 0;
    auto const entry = [&](Thread&) -> std::expected<void, CallError> {
        ++runs;
        return {};
    };
    auto first = harness.scheduler().createStagedThread(task, entry, SubtaskResolved { .subtask = &never });
    auto second = harness.scheduler().createStagedThread(task, entry, SubtaskResolved { .subtask = &never });
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    auto const refused = harness.scheduler().createStagedThread(task, entry, Always {});
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == TrapCode::Threads);
    CHECK(task.threadCount() == 2);
    CHECK(harness.scheduler().tick() == TickOutcome::Idle);
    harness.scheduler().releaseFiberless(first->get());
    CHECK(task.threadCount() == 1);
    CHECK(harness.scheduler().liveThreads() == 1);
    harness.scheduler().unwindAll();
    CHECK(runs == 0);
    CHECK(harness.scheduler().liveThreads() == 0);
    CHECK(task.threadCount() == 0);
    CHECK(harness.budget().charged() == 0);
    harness.tasks().end(task.id());
}

TEST_CASE("Scheduler.currentTaskIsTheInnermostCall")
{
    // definitions.py's current_thread() and current_task(): a thread's own, or the seatless thread of the
    // call on its stack that runs inline, and that thread's task; on the host's stack, only such a call's.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto& scheduler = harness.scheduler();
    auto& own = harness.tasks().begin(0, TaskExclusivity::Shared);
    auto& borrowed = harness.tasks().begin(0, TaskExclusivity::Exclusive);
    auto seatless = std::optional<Thread> {};
    seatless.emplace(scheduler, borrowed, ThreadBody { std::in_place_type<Seatless> });
    CHECK(seatless->state() == ThreadState::Running);
    CHECK(scheduler.currentTask() == nullptr);
    CHECK(scheduler.innermostThread() == nullptr);
    CHECK(scheduler.exchangeInnermost(&*seatless) == nullptr);
    CHECK(scheduler.innermostThread() == &*seatless);
    CHECK(scheduler.currentTask() == &borrowed);
    CHECK(scheduler.currentThread() == nullptr);
    CHECK(scheduler.exchangeInnermost(nullptr) == &*seatless);
    auto seen = std::vector<Task*> {};
    auto innermost = std::vector<Thread*> {};
    auto made = scheduler.createThread(own, [&](Thread& self) -> std::expected<void, CallError> {
        seen.push_back(scheduler.currentTask());
        innermost.push_back(scheduler.innermostThread());
        auto* const enclosing = scheduler.exchangeInnermost(&*seatless);
        seen.push_back(scheduler.currentTask());
        innermost.push_back(scheduler.innermostThread());
        // The seatless thread may not block, and the thread whose stack it borrows does not block for it; its
        // yield returns at once.
        auto const blocked = seatless->suspend(Cancellable::No);
        CHECK((!blocked && blocked.error().code == TrapCode::BlockSync));
        CHECK(seatless->yield(Cancellable::No) == WaitOutcome::Resumed);
        CHECK(self.state() == ThreadState::Running);
        std::ignore = scheduler.exchangeInnermost(enclosing);
        seen.push_back(scheduler.currentTask());
        innermost.push_back(scheduler.innermostThread());
        return {};
    });
    REQUIRE(made.has_value());
    auto* const thread = &made->get();
    REQUIRE(scheduler.resume(*thread).has_value());
    CHECK(seen == std::vector<Task*> { &own, &borrowed, &own });
    CHECK(innermost == std::vector<Thread*> { thread, &*seatless, thread });
    CHECK(scheduler.currentTask() == nullptr);
    CHECK(borrowed.threadCount() == 1);
    seatless.reset();
    CHECK(borrowed.threadCount() == 0);
    harness.tasks().end(borrowed.id());
    harness.tasks().end(own.id());
}

TEST_CASE("Scheduler.publishesTheInnermostThreadsSlots")
{
    // context.get and context.set read the slots published last, so wherever the innermost thread changes,
    // its slots are published: a resume, a switch between threads, a seatless call's begin and end, and the
    // return to the host's stack.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto& scheduler = harness.scheduler();
    auto& borrowed = harness.tasks().begin(0, TaskExclusivity::Exclusive);
    auto seatless = std::optional<Thread> {};
    seatless.emplace(scheduler, borrowed, ThreadBody { std::in_place_type<Seatless> });
    auto published = std::vector<uint64_t const*> {};
    auto const note = [&] {
        published.push_back(harness.switcher().contextSlots());
    };
    Thread* second = nullptr;
    auto& first = harness.thread([&](Thread& self) -> std::expected<void, CallError> {
        note();
        auto* const enclosing = scheduler.exchangeInnermost(&*seatless);
        note();
        std::ignore = scheduler.exchangeInnermost(enclosing);
        note();
        auto const switched = self.suspendThenResume(*second, Cancellable::No);
        note();
        return outcomeOf(switched);
    });
    second = &harness.thread([&](Thread&) -> std::expected<void, CallError> {
        note();
        return {};
    });
    // Read while both live: a thread is released as it exits.
    auto const* const ofFirst = first.storage().data();
    auto const* const ofSecond = second->storage().data();
    auto const* const ofSeatless = seatless->storage().data();
    CHECK(harness.switcher().contextSlots() == nullptr);
    REQUIRE(scheduler.resume(first));
    CHECK(published == std::vector { ofFirst, ofSeatless, ofFirst, ofSecond });
    CHECK(harness.switcher().contextSlots() == nullptr);
    published.clear();
    REQUIRE(scheduler.resume(first));
    CHECK(published == std::vector { ofFirst });
    CHECK(harness.switcher().contextSlots() == nullptr);
    // On the host's stack a seatless call is the only thread there is.
    CHECK(scheduler.exchangeInnermost(&*seatless) == nullptr);
    CHECK(harness.switcher().contextSlots() == ofSeatless);
    CHECK(scheduler.exchangeInnermost(nullptr) == &*seatless);
    CHECK(harness.switcher().contextSlots() == nullptr);
    seatless.reset();
    harness.tasks().end(borrowed.id());
}

TEST_CASE("Scheduler.resumedFiberGetsItsSeatlessThreadsSlots")
{
    // A fiber never suspends under a seatless call itself (Thread::block() refuses it, BlockSync), but it
    // waits there while a loop nested in the call runs other threads: each time one of them suspends or
    // exits, the fiber goes on in the seatless call, with that call's slots, not its own thread's.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto& scheduler = harness.scheduler();
    auto& borrowed = harness.tasks().begin(0, TaskExclusivity::Exclusive);
    auto seatless = std::optional<Thread> {};
    seatless.emplace(scheduler, borrowed, ThreadBody { std::in_place_type<Seatless> });
    auto published = std::vector<uint64_t const*> {};
    auto const note = [&] {
        published.push_back(harness.switcher().contextSlots());
    };
    auto& nested = harness.thread([&](Thread& self) {
        note();
        auto const suspended = self.suspend(Cancellable::No);
        note();
        return outcomeOf(suspended);
    });
    auto& outer = harness.thread([&](Thread&) -> std::expected<void, CallError> {
        auto* const enclosing = scheduler.exchangeInnermost(&*seatless);
        // Until it suspends, then until it exits.
        for ([[maybe_unused]] auto const run: std::views::iota(0, 2))
        {
            if (auto resumed = scheduler.resume(nested); !resumed)
                return resumed;
            note();
        }
        std::ignore = scheduler.exchangeInnermost(enclosing);
        note();
        return {};
    });
    auto const* const ofNested = nested.storage().data();
    auto const* const ofOuter = outer.storage().data();
    auto const* const ofSeatless = seatless->storage().data();
    REQUIRE(scheduler.resume(outer));
    CHECK(published == std::vector { ofNested, ofSeatless, ofNested, ofSeatless, ofOuter });
    CHECK(harness.switcher().contextSlots() == nullptr);
    seatless.reset();
    harness.tasks().end(borrowed.id());
}

namespace
{

/// What a loop waits for in the host's completions: a subtask a completion resolves.
struct HostSubtask
{
    /// A completion that resolves it, and ends its host call (@p completions' count).
    [[nodiscard]] auto resolving(isoline::component::runtime::testing::FakeCompletions& completions)
    {
        return [this, &completions]() -> std::expected<void, CallError> {
            subtask.markStarted();
            subtask.resolve(isoline::component::runtime::Subtask::State::Returned, {});
            --completions.open;
            return {};
        };
    }

    isoline::component::runtime::Subtask subtask {};
};

} // namespace

TEST_CASE("Scheduler.tickDrainsTheHostsCompletions")
{
    // Reconciliation item 8: a tick runs what the host posted before it looks for a thread, and says whether
    // the host may still make one ready. It never waits.
    auto harness = SchedulerHarness {};
    auto& completions = harness.completions();
    CHECK(harness.scheduler().tick() == TickOutcome::Idle);
    completions.open = 1;
    CHECK(harness.scheduler().tick() == TickOutcome::AwaitingHost);
    auto host = HostSubtask {};
    completions.posted.emplace_back(host.resolving(completions));
    CHECK(harness.scheduler().tick() == TickOutcome::Idle);
    CHECK(host.subtask.resolved());
    CHECK(completions.waits == 0);
}

TEST_CASE("Scheduler.tickRunsTheThreadACompletionMadeReady")
{
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto& completions = harness.completions();
    auto host = HostSubtask {};
    auto woken = 0;
    auto& waiting = harness.thread([&](Thread& self) -> std::expected<void, CallError> {
        if (auto waited = self.waitUntil(SubtaskResolved { .subtask = &host.subtask }, Cancellable::No);
            !waited)
            return outcomeOf(std::move(waited));
        ++woken;
        return {};
    });
    REQUIRE(harness.scheduler().resume(waiting).has_value());
    completions.open = 1;
    CHECK(harness.scheduler().tick() == TickOutcome::AwaitingHost);
    completions.posted.emplace_back(host.resolving(completions));
    CHECK(harness.scheduler().tick() == TickOutcome::Ran);
    CHECK(woken == 1);
    CHECK(harness.scheduler().liveThreads() == 0);
}

TEST_CASE("Scheduler.loopsWaitForTheHost")
{
    // runUntil() and the sync-callee loop (D10): nothing ready, one host call outstanding. They wait, and a
    // wake that resolved nothing (a spurious one, another call's release) has them drain, count and wait
    // again; the completion that resolves what they run for ends them, with no thread to run.
    auto harness = SchedulerHarness {};
    auto& completions = harness.completions();
    auto host = HostSubtask {};
    completions.open = 3;
    completions.onWait = [&]() -> std::expected<void, CallError> {
        if (completions.waits == 1)
            --completions.open; // another host call, abandoned
        if (completions.waits == 3)
            completions.posted.emplace_back(host.resolving(completions));
        return {};
    };
    auto const done = SubtaskResolved { .subtask = &host.subtask };
    SECTION("runUntil")
    {
        CHECK(harness.scheduler().runUntil(done) == isoline::component::runtime::RunOutcome::Done);
    }
    SECTION("runInstanceUntil")
    {
        CHECK(harness.scheduler().runInstanceUntil(0, done).has_value());
    }
    CHECK(completions.waits == 3);
    CHECK(completions.open == 1);
}

TEST_CASE("Scheduler.loopsEndWhenTheHostLetsGo")
{
    // Each outstanding host call is abandoned in turn, and each release wakes the wait: only once none is
    // left can nothing change, which is the loop's deadlock.
    auto harness = SchedulerHarness {};
    auto& completions = harness.completions();
    completions.open = 2;
    completions.onWait = [&]() -> std::expected<void, CallError> {
        --completions.open;
        return {};
    };
    auto const never = isoline::component::runtime::Subtask {};
    auto const done = SubtaskResolved { .subtask = &never };
    SECTION("runUntil")
    {
        CHECK(harness.scheduler().runUntil(done) == isoline::component::runtime::RunOutcome::Idle);
    }
    SECTION("runInstanceUntil")
    {
        auto const ran = harness.scheduler().runInstanceUntil(0, done);
        REQUIRE_FALSE(ran.has_value());
        CHECK(std::get<Trap>(ran.error()).code == TrapCode::BlockSync);
    }
    CHECK(completions.waits == 2);
}

TEST_CASE("Scheduler.runUntilEndsAtItsDeadline")
{
    // A host call that never completes: the loop parks no later than its deadline, on the clock the
    // completions measure waits on, and gives up there, the call still running.
    auto harness = SchedulerHarness {};
    auto& completions = harness.completions();
    completions.open = 1;
    completions.clock = isoline::runtime::MonotonicTime { 1000 };
    auto const deadline = isoline::runtime::MonotonicTime { 1500 };
    completions.onWait = [&]() -> std::expected<void, CallError> {
        completions.clock.nanoseconds += 200;
        return {};
    };
    auto const never = isoline::component::runtime::Subtask {};
    auto const done = SubtaskResolved { .subtask = &never };
    CHECK(harness.scheduler().runUntil(done, deadline) == isoline::component::runtime::RunOutcome::TimedOut);
    CHECK(completions.waits == 3);
    CHECK(completions.lastSuspended.earliestDeadline == deadline);
    CHECK(completions.open == 1);
}

TEST_CASE("Scheduler.runUntilAtItsDeadlineStillRunsWhatIsReady")
{
    // A deadline already passed: what was posted runs, and only then does the loop give up rather than park.
    auto harness = SchedulerHarness {};
    auto& completions = harness.completions();
    auto host = HostSubtask {};
    completions.open = 1;
    completions.clock = isoline::runtime::MonotonicTime { 2000 };
    completions.posted.emplace_back(host.resolving(completions));
    auto const done = SubtaskResolved { .subtask = &host.subtask };
    CHECK(harness.scheduler().runUntil(done, isoline::runtime::MonotonicTime { 1000 })
          == isoline::component::runtime::RunOutcome::Done);
    CHECK(completions.waits == 0);
    auto const never = isoline::component::runtime::Subtask {};
    completions.open = 1;
    CHECK(harness.scheduler().runUntil(SubtaskResolved { .subtask = &never },
                                       isoline::runtime::MonotonicTime { 1000 })
          == isoline::component::runtime::RunOutcome::TimedOut);
    CHECK(completions.waits == 0);
}

TEST_CASE("Scheduler.instanceLoopWaitsOnlyForItsOwnHostCalls")
{
    // The sync-callee loop (D10) resumes only its instance's threads, and another instance's host call can
    // make only that instance's threads ready: with nothing else outstanding, the loop is BlockSync at once.
    // Its own instance's call it waits for, as runUntil() waits for any.
    auto harness = SchedulerHarness {};
    auto& completions = harness.completions();
    completions.open = 1;
    completions.foreign = 1;
    completions.onWait = [&]() -> std::expected<void, CallError> {
        if (completions.waits > 1)
            return std::unexpected { CallError { trapOf(TrapCode::Interrupted) } };
        --completions.open;
        --completions.foreign;
        return {};
    };
    auto const never = isoline::component::runtime::Subtask {};
    auto const done = SubtaskResolved { .subtask = &never };
    auto const instance = GENERATE(0U, 1U);
    auto const ran = harness.scheduler().runInstanceUntil(instance, done);
    REQUIRE_FALSE(ran.has_value());
    CHECK(std::get<Trap>(ran.error()).code == TrapCode::BlockSync);
    CHECK(completions.waits == instance);
}

TEST_CASE("Scheduler.loopsEndAtACompletionsFailureAndAnInterrupt")
{
    auto harness = SchedulerHarness {};
    auto& completions = harness.completions();
    auto const never = isoline::component::runtime::Subtask {};
    auto const done = SubtaskResolved { .subtask = &never };
    auto const failing = []() -> std::expected<void, CallError> {
        return std::unexpected { CallError { trapOf(TrapCode::CannotLeave) } };
    };
    auto const codeOf = [&](int loop) {
        auto const error = [&] {
            switch (loop)
            {
                case 0: return harness.scheduler().tick().error();
                case 1: return harness.scheduler().runUntil(done).error();
                default: return harness.scheduler().runInstanceUntil(0, done).error();
            }
        }();
        return std::get<Trap>(error).code;
    };
    completions.open = 1;
    for (auto const loop: { 0, 1, 2 })
    {
        completions.posted.emplace_back(failing);
        CHECK(codeOf(loop) == TrapCode::CannotLeave);
    }
    CHECK(completions.waits == 0);
    completions.onWait = []() -> std::expected<void, CallError> {
        return std::unexpected { CallError { trapOf(TrapCode::Interrupted) } };
    };
    for (auto const loop: { 1, 2 })
        CHECK(codeOf(loop) == TrapCode::Interrupted);
}

TEST_CASE("Scheduler.aThreadMadeAtAStopThatFailsEndsTheWaitForIt")
{
    // A debugger's client calls the guest at a stop, whose callee makes a thread: that one runs, and its
    // error is the call's. One of before the stop does not run.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto& scheduler = harness.scheduler();
    auto hasOldRun = false;
    auto const failing = [](Thread& self) -> std::expected<void, CallError> {
        if (auto waited = self.waitUntil(Always {}, Cancellable::No); !waited)
            return outcomeOf(std::move(waited));
        return std::unexpected { CallError { trapOf(TrapCode::CannotLeave) } };
    };
    auto& old = harness.thread([&](Thread& self) -> std::expected<void, CallError> {
        if (auto waited = self.waitUntil(Always {}, Cancellable::No); !waited)
            return outcomeOf(std::move(waited));
        hasOldRun = true;
        return {};
    });
    // Threads that entered their instance have an index there.
    auto table = ThreadIndexTable { 8 };
    REQUIRE(table.add(old).has_value());
    REQUIRE(scheduler.resume(old));
    scheduler.hold();
    auto& made = harness.thread(failing);
    REQUIRE(table.add(made).has_value());
    REQUIRE(scheduler.resume(made));
    auto const never = Subtask {};
    auto const ran = scheduler.runInstanceUntil(0, SubtaskResolved { .subtask = &never });
    REQUIRE_FALSE(ran.has_value());
    CHECK(std::get<Trap>(ran.error()).code == TrapCode::CannotLeave);
    CHECK_FALSE(hasOldRun);
    scheduler.letGo();
}
