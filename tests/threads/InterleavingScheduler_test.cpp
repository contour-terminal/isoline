// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

#include "InterleavingScheduler.hpp"
#include "ScheduledGuests.hpp"
#include <isoline/api/Types.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Waiting.hpp>

using isoline::api::Engine;
using isoline::api::HeapMemoryAllocator;
using isoline::api::I32;
using isoline::api::I64;
using isoline::api::Imports;
using isoline::api::Module;
using isoline::api::Store;
using isoline::api::TrapCode;
using isoline::api::Value;
using isoline::runtime::PollSite;
using isoline::testing::AgentObservation;
using isoline::testing::AgentProgram;
using isoline::testing::Handover;
using isoline::testing::InterleavingScheduler;
using isoline::testing::NoAgent;
using isoline::testing::OutsideWakes;
using isoline::testing::ScheduleChoice;
using isoline::testing::SchedulerError;
using isoline::testing::ScheduleStep;
using isoline::testing::threads::callExport;
using isoline::testing::threads::CallOutcome;
using isoline::testing::threads::importsOf;
using isoline::testing::threads::loadText;
using isoline::testing::threads::scheduledBy;
using isoline::testing::threads::sharedMemoryOf;
using isoline::testing::threads::threadsEngine;

namespace
{

/// How long a run may take before it fails: far beyond any of these runs, whose time is virtual.
constexpr auto RunDeadline = std::chrono::milliseconds { 60'000 };

/// A guest on env.mem: add (an atomic increment of the word at 0, returning the old value), wait
/// (memory.atomic.wait32 of address, expected and timeout), notify (of address and count), and spin (a loop
/// that never ends).
constexpr auto Guest = std::string_view { R"((module (import "env" "mem" (memory 1 1 shared))
    (func (export "add") (result i32) (i32.atomic.rmw.add (i32.const 0) (i32.const 1)))
    (func (export "wait") (param i32 i32 i64) (result i32)
        (memory.atomic.wait32 (local.get 0) (local.get 1) (local.get 2)))
    (func (export "notify") (param i32 i32) (result i32)
        (memory.atomic.notify (local.get 0) (local.get 1)))
    (func (export "spin") (loop $again (br $again)))))" };

/// What an observation records of a trap: its code, above every i32 result.
constexpr auto TrapMark = uint64_t { 1 } << 32U;

/// Appends what a call gave to @p observation: its results, or its trap marked (TrapMark); nothing when it
/// failed otherwise, which the test sees as a value missing.
void record(AgentObservation& observation, std::optional<CallOutcome> const& outcome)
{
    if (!outcome)
        return;
    if (auto const* const words = std::get_if<std::vector<uint32_t>>(&*outcome))
        std::ranges::copy(*words, std::back_inserter(observation.values));
    else
        observation.values.push_back(TrapMark | static_cast<uint64_t>(std::get<TrapCode>(*outcome)));
}

/// What an observation records of a trap with @p code.
[[nodiscard]] constexpr uint64_t trapped(TrapCode code) noexcept
{
    return TrapMark | static_cast<uint64_t>(code);
}

/// The calls one agent makes: an export and its arguments.
struct Call
{
    std::string_view name;
    std::vector<Value> args;
};

/// A program that runs @p calls, in order, on a store of its own instantiating @p module against
/// @p imports, and observes what each gave.
[[nodiscard]] AgentProgram callsOf(Engine const& engine,
                                   Module const& module,
                                   Imports const& imports,
                                   std::vector<Call> calls)
{
    return AgentProgram { [&engine, &module, &imports, calls = std::move(calls)](
                              InterleavingScheduler& scheduler) {
        auto observation = AgentObservation {};
        auto allocator = HeapMemoryAllocator {};
        auto store = Store { engine, allocator, scheduledBy(scheduler) };
        scheduler.enlist(store.interrupter());
        auto const instance = store.instantiate(module, imports);
        if (!instance)
            return observation;
        for (auto const& call: calls)
            record(observation, callExport(*instance, call.name, call.args));
        return observation;
    } };
}

/// A wait call of @p address for 0, of @p timeout nanoseconds (forever when negative).
[[nodiscard]] Call waitCall(uint32_t address, int64_t timeout)
{
    return Call { .name = "wait",
                  .args = { I32 { address }, I32 { 0 }, I64 { static_cast<uint64_t>(timeout) } } };
}

/// A notify call of @p address waking up to @p count.
[[nodiscard]] Call notifyCall(uint32_t address, uint32_t count)
{
    return Call { .name = "notify", .args = { I32 { address }, I32 { count } } };
}

/// The virtual nanoseconds of @p seconds.
[[nodiscard]] constexpr int64_t virtualSeconds(int64_t seconds) noexcept
{
    return seconds * 1'000'000'000;
}

} // namespace

TEST_CASE("Scheduler.sameSeedSameTrace", "[threading][atomics]")
{
    // Three agents each add to one word eight times, every add a schedule point: the same seed gives the
    // same handovers and the same observations a hundred times over, and another seed another schedule.
    constexpr auto Agents = 3U;
    constexpr auto Adds = 8U;
    constexpr auto Runs = 100;
    auto const engine = threadsEngine();
    auto const module = loadText(engine, Guest);
    auto memory = sharedMemoryOf(engine);
    auto const imports = importsOf(memory);
    auto const programs = std::vector<AgentProgram>(
        Agents,
        callsOf(engine, module, imports, std::vector<Call>(Adds, Call { .name = "add", .args = {} })));
    auto const traceOf = [&](uint64_t seed) {
        REQUIRE(memory.atomicStore<uint32_t>(0, 0).has_value());
        auto scheduler = InterleavingScheduler { seed, ScheduleChoice::Seeded, Agents };
        auto const observed = scheduler.run(programs, RunDeadline);
        REQUIRE(observed.has_value());
        auto const trace = scheduler.trace();
        return std::pair { std::vector<ScheduleStep> { trace.begin(), trace.end() }, *observed };
    };

    auto const [firstTrace, firstObservations] = traceOf(7);
    // Every add of every agent returned a distinct old value, so each ran once and atomically.
    auto olds = std::vector<uint64_t> {};
    for (auto const& observation: firstObservations)
        std::ranges::copy(observation.values, std::back_inserter(olds));
    std::ranges::sort(olds);
    auto expected = std::vector<uint64_t> {};
    for (auto const old: std::views::iota(uint64_t { 0 }, uint64_t { Agents } * Adds))
        expected.push_back(old);
    CHECK(olds == expected);
    // The adds of the agents interleave: some handover went from one agent to another mid-run.
    CHECK(std::ranges::count_if(firstTrace,
                                [](ScheduleStep const& step) {
                                    return step.cause == Handover::SchedulePoint && step.from != step.to;
                                })
          > 0);

    auto same = 0;
    for ([[maybe_unused]] auto const run: std::views::iota(0, Runs))
    {
        auto const [trace, observations] = traceOf(7);
        same += trace == firstTrace && observations == firstObservations ? 1 : 0;
    }
    CHECK(same == Runs);
    CHECK(traceOf(8).first != firstTrace);
}

TEST_CASE("Scheduler.virtualTimeAdvancesWhenAllParked", "[threading][atomics]")
{
    // Virtual time moves only when every agent left is parked, and then to the earliest deadline: a wait of
    // virtual seconds ends at once on the wall clock.
    auto const engine = threadsEngine();
    auto const module = loadText(engine, Guest);
    auto memory = sharedMemoryOf(engine);
    auto const imports = importsOf(memory);
    auto const started = std::chrono::steady_clock::now();

    SECTION("to the earliest deadline, waking the agent whose wait ends then")
    {
        // The first agent times out after 5 s and wakes the second, which waits forever: the clock stops at 5
        // s.
        auto scheduler = InterleavingScheduler { 1, ScheduleChoice::Seeded, 2 };
        auto const programs = std::vector {
            callsOf(engine, module, imports, { waitCall(0, virtualSeconds(5)), notifyCall(4, 1) }),
            callsOf(engine, module, imports, { waitCall(4, -1) }),
        };
        auto const observed = scheduler.run(programs, RunDeadline);
        REQUIRE(observed.has_value());
        CHECK((*observed)[0].values == std::vector<uint64_t> { 2, 1 });
        CHECK((*observed)[1].values == std::vector<uint64_t> { 0 });
        CHECK(scheduler.clock().now().nanoseconds == uint64_t { 5'000'000'000 });
    }
    SECTION("deadline by deadline, as each agent left parks")
    {
        auto scheduler = InterleavingScheduler { 1, ScheduleChoice::Seeded, 2 };
        auto const programs = std::vector {
            callsOf(engine, module, imports, { waitCall(0, virtualSeconds(5)) }),
            callsOf(engine, module, imports, { waitCall(4, virtualSeconds(10)) }),
        };
        auto const observed = scheduler.run(programs, RunDeadline);
        REQUIRE(observed.has_value());
        CHECK((*observed)[0].values == std::vector<uint64_t> { 2 });
        CHECK((*observed)[1].values == std::vector<uint64_t> { 2 });
        CHECK(scheduler.clock().now().nanoseconds == uint64_t { 10'000'000'000 });
    }
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds { 5 });
}

TEST_CASE("Scheduler.deadlockReportedNotHung", "[threading][atomics]")
{
    // Two agents each wait forever where nobody notifies: once both are parked the run is a deadlock, which
    // it reports, interrupting both stores, so each wait ends Interrupted and the run returns at once.
    auto const engine = threadsEngine();
    auto const module = loadText(engine, Guest);
    auto memory = sharedMemoryOf(engine);
    auto const imports = importsOf(memory);
    auto outcomes = std::array<std::optional<CallOutcome>, 2> {};
    auto const waitingForever = [&](std::size_t agent, uint32_t address) {
        return AgentProgram { [&, agent, address](InterleavingScheduler& scheduler) {
            auto allocator = HeapMemoryAllocator {};
            auto store = Store { engine, allocator, scheduledBy(scheduler) };
            scheduler.enlist(store.interrupter());
            if (auto const instance = store.instantiate(module, imports))
                outcomes.at(agent) = callExport(*instance, "wait", waitCall(address, -1).args);
            return AgentObservation {};
        } };
    };
    auto scheduler = InterleavingScheduler { 3, ScheduleChoice::Seeded, 2 };
    auto const started = std::chrono::steady_clock::now();
    auto const observed =
        scheduler.run(std::vector { waitingForever(0, 0), waitingForever(1, 4) }, RunDeadline);
    REQUIRE_FALSE(observed.has_value());
    CHECK(observed.error() == SchedulerError::Deadlock);
    CHECK(std::chrono::steady_clock::now() - started < RunDeadline / 2);
    for (auto const& outcome: outcomes)
        CHECK(outcome == std::optional { CallOutcome { TrapCode::Interrupted } });
    REQUIRE_FALSE(scheduler.trace().empty());
    CHECK(scheduler.trace().back().cause == Handover::Park);
    CHECK(scheduler.trace().back().to == NoAgent);
}

TEST_CASE("Scheduler.isItsOwnWaitEnvironment", "[threading][atomics]")
{
    // The waiter a scheduled store parks through and the clock it measures its deadlines on are the
    // scheduler's, from its one IWaitEnvironment: a wait of 3 virtual seconds parks as a handover, ends timed
    // out at once on the wall clock, and leaves the scheduler's clock at 3 s.
    auto const engine = threadsEngine();
    auto const module = loadText(engine, Guest);
    auto memory = sharedMemoryOf(engine);
    auto const imports = importsOf(memory);
    auto scheduler = InterleavingScheduler { 5, ScheduleChoice::Seeded, 1 };
    auto& environment = static_cast<isoline::runtime::IWaitEnvironment&>(scheduler);
    CHECK(&environment.clock() == &scheduler.clock());
    CHECK(&environment.clock() != &isoline::runtime::steadyClock());
    CHECK(&environment.waiter() == &scheduler.waiter());
    CHECK(environment.interruptWake() == nullptr);
    CHECK(environment.clock().now().nanoseconds == 0);

    auto const started = std::chrono::steady_clock::now();
    auto const observed = scheduler.run(
        std::vector { callsOf(engine, module, imports, { waitCall(0, virtualSeconds(3)) }) }, RunDeadline);
    REQUIRE(observed.has_value());
    CHECK((*observed)[0].values == std::vector<uint64_t> { 2 });
    CHECK(environment.clock().now().nanoseconds == uint64_t { 3'000'000'000 });
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds { 3 });
    CHECK(std::ranges::any_of(scheduler.trace(), [](ScheduleStep const& step) {
        return step.cause == Handover::Park && step.site == PollSite::AtomicWait;
    }));
}

TEST_CASE("Scheduler.missedDeadlineInterruptsTheAgents", "[threading][atomics]")
{
    // An agent that never ends misses the run's deadline: its store is interrupted, its call traps, and the
    // run reports the deadline.
    auto const engine = threadsEngine();
    auto const module = loadText(engine, Guest);
    auto memory = sharedMemoryOf(engine);
    auto const imports = importsOf(memory);
    auto scheduler = InterleavingScheduler { 9, ScheduleChoice::Seeded, 2 };
    auto spun = AgentObservation {};
    auto const programs = std::vector {
        AgentProgram { [&](InterleavingScheduler& running) {
            spun = callsOf(engine, module, imports, { Call { .name = "spin", .args = {} } }).body(running);
            return spun;
        } },
        callsOf(engine, module, imports, { Call { .name = "add", .args = {} } }),
    };
    auto const observed = scheduler.run(programs, std::chrono::milliseconds { 200 });
    REQUIRE_FALSE(observed.has_value());
    CHECK(observed.error() == SchedulerError::DeadlineExceeded);
    CHECK(spun.values == std::vector { trapped(TrapCode::Interrupted) });
}

TEST_CASE("Scheduler.throwingProgramIsReported", "[threading]")
{
    // A program that throws ends the run early: the other agents run freely to their ends, and the run
    // reports the throw.
    auto const engine = threadsEngine();
    auto const module = loadText(engine, Guest);
    auto memory = sharedMemoryOf(engine);
    auto const imports = importsOf(memory);
    auto scheduler = InterleavingScheduler { 11, ScheduleChoice::Seeded, 2 };
    auto const programs = std::vector {
        AgentProgram { [](InterleavingScheduler& /*scheduler*/) -> AgentObservation {
            throw std::runtime_error { "a broken harness" };
        } },
        callsOf(engine, module, imports, { Call { .name = "add", .args = {} } }),
    };
    auto const observed = scheduler.run(programs, RunDeadline);
    REQUIRE_FALSE(observed.has_value());
    CHECK(observed.error() == SchedulerError::AgentThrew);
    CHECK(scheduler.failure() == std::optional { SchedulerError::AgentThrew });
}

TEST_CASE("Scheduler.recordsTheStart", "[threading][atomics]")
{
    // Every run's trace begins with the start: no agent held the baton, and the first agent holds it.
    auto const engine = threadsEngine();
    auto const module = loadText(engine, Guest);
    auto memory = sharedMemoryOf(engine);
    auto const imports = importsOf(memory);
    auto scheduler = InterleavingScheduler { 13, ScheduleChoice::Seeded, 2 };
    auto const programs =
        std::vector { callsOf(engine, module, imports, { Call { .name = "add", .args = {} } }),
                      callsOf(engine, module, imports, { Call { .name = "add", .args = {} } }) };
    for ([[maybe_unused]] auto const run: std::views::iota(0, 2))
    {
        REQUIRE(scheduler.run(programs, RunDeadline).has_value());
        REQUIRE_FALSE(scheduler.trace().empty());
        CHECK(scheduler.trace().front()
              == ScheduleStep { .from = NoAgent,
                                .cause = Handover::Start,
                                .site = PollSite::FunctionEntry,
                                .to = 0,
                                .virtualNanoseconds = 0 });
        CHECK(std::ranges::count(scheduler.trace(), Handover::Start, &ScheduleStep::cause) == 1);
    }
}

TEST_CASE("Scheduler.outsideNotifyWakesAParkedRun", "[threading][atomics]")
{
    // Where something outside the run may wake its agents, every agent left parked forever is no deadlock:
    // the run waits, and a notify from outside (here the host's, through the shared memory) wakes the agent,
    // which ends woken.
    auto const engine = threadsEngine();
    auto const module = loadText(engine, Guest);
    auto memory = sharedMemoryOf(engine);
    auto const imports = importsOf(memory);
    auto scheduler = InterleavingScheduler { 15, ScheduleChoice::Seeded, 1, OutsideWakes::Possible };
    auto notifier = std::thread { [&memory] {
        // The agent's wait is queued once a notify counts it.
        while (memory.notify(0, 1) != std::expected<uint32_t, isoline::api::MemoryAccessError> { 1 })
            std::this_thread::sleep_for(std::chrono::milliseconds { 1 });
    } };
    auto const observed =
        scheduler.run(std::vector { callsOf(engine, module, imports, { waitCall(0, -1) }) }, RunDeadline);
    notifier.join();
    REQUIRE(observed.has_value());
    CHECK((*observed)[0].values == std::vector<uint64_t> { 0 });
    CHECK(std::ranges::count(scheduler.trace(), Handover::Wake, &ScheduleStep::cause) == 1);
}

TEST_CASE("Scheduler.outsideWakesLetVirtualTimeFollowTheWallClock", "[threading][atomics]")
{
    // Where something outside may wake the agents, virtual time must not outrun it: a wait of 20 virtual
    // milliseconds that nobody notifies times out once 20 ms passed on the wall clock, not at once.
    auto const engine = threadsEngine();
    auto const module = loadText(engine, Guest);
    auto memory = sharedMemoryOf(engine);
    auto const imports = importsOf(memory);
    constexpr auto Timeout = std::chrono::milliseconds { 20 };
    auto scheduler = InterleavingScheduler { 17, ScheduleChoice::Seeded, 1, OutsideWakes::Possible };
    auto const started = std::chrono::steady_clock::now();
    auto const observed = scheduler.run(
        std::vector {
            callsOf(engine,
                    module,
                    imports,
                    { waitCall(0, std::chrono::duration_cast<std::chrono::nanoseconds>(Timeout).count()) }) },
        RunDeadline);
    REQUIRE(observed.has_value());
    CHECK((*observed)[0].values == std::vector<uint64_t> { 2 });
    CHECK(std::chrono::steady_clock::now() - started >= Timeout);
    CHECK(scheduler.clock().now().nanoseconds
          >= static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Timeout).count()));
    CHECK(std::ranges::count(scheduler.trace(), Handover::Wake, &ScheduleStep::cause) == 1);
}

TEST_CASE("Scheduler.outsideWakesEndAtTheDeadline", "[threading][atomics]")
{
    // Where something outside may wake the agents but nothing does, the run waits until its deadline, then
    // interrupts: the deadline, never a deadlock, as an outside interrupt is seen while the run waits.
    auto const engine = threadsEngine();
    auto const module = loadText(engine, Guest);
    auto memory = sharedMemoryOf(engine);
    auto const imports = importsOf(memory);
    constexpr auto Deadline = std::chrono::milliseconds { 50 };
    auto scheduler = InterleavingScheduler { 19, ScheduleChoice::Seeded, 1, OutsideWakes::Possible };
    auto waited = AgentObservation {};
    auto const programs = std::vector { AgentProgram { [&](InterleavingScheduler& running) {
        waited = callsOf(engine, module, imports, { waitCall(0, -1) }).body(running);
        return waited;
    } } };
    auto const started = std::chrono::steady_clock::now();
    auto const observed = scheduler.run(programs, Deadline);
    REQUIRE_FALSE(observed.has_value());
    CHECK(observed.error() == SchedulerError::DeadlineExceeded);
    CHECK(std::chrono::steady_clock::now() - started >= Deadline);
    CHECK(waited.values == std::vector { trapped(TrapCode::Interrupted) });
}
