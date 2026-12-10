// SPDX-License-Identifier: Apache-2.0
//
// Compiled code keeps a shared memory's bound across accesses, and reloads it wherever another agent's grow
// may have become visible (P21 Task 15, D4): after an atomic access, and after a schedule-point poll when the
// observer's polls are emitted. Each case caches the bound at one page, lets another agent grow the memory
// and write the new page, and then reads that page: a stale bound traps, a reloaded one reads the value.
// And the compare-exchange and LL/SC loops of the read-modify-writes the CPU has no instruction for retry
// until they store, under real contention (Task 16's review, M1).
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "CompiledFeatureSets.hpp"
#include "InterleavingScheduler.hpp"
#include "ScheduledGuests.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/api/SharedMemory.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/compiler/ObserverPolls.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CompiledExecutor.hpp>

using isoline::Feature;
using isoline::FeatureSet;
using isoline::api::Engine;
using isoline::api::EngineConfig;
using isoline::api::ExecutionEngine;
using isoline::api::HeapMemoryAllocator;
using isoline::api::Imports;
using isoline::api::MemoryType;
using isoline::api::Module;
using isoline::api::SharedMemory;
using isoline::api::Store;
using isoline::compiler::ObserverPolls;
using isoline::compiler::machine::CpuFeatures;
using isoline::testing::AgentObservation;
using isoline::testing::AgentProgram;
using isoline::testing::compiledFeatureSetsOf;
using isoline::testing::InterleavingScheduler;
using isoline::testing::ScheduleChoice;
using isoline::testing::threads::callExport;
using isoline::testing::threads::importsOf;
using isoline::testing::threads::loadText;
using isoline::testing::threads::scheduledBy;

namespace
{

/// The word the grower writes to the new page, at its fourth byte: what a reader that sees the grow reads.
constexpr auto Grown = uint32_t { 7 };

/// How long a case's agents may take before it fails: far beyond any of these runs.
constexpr auto Deadline = std::chrono::seconds { 30 };

/// The compiled engine with threads, explicit bounds checks, the observer's polls @p polls, and code for
/// the CPU features @p features.
[[nodiscard]] Engine compiledThreadsEngine(ObserverPolls polls, CpuFeatures features)
{
    auto config =
        EngineConfig { .features = isoline::api::compiledPart(FeatureSet::wasm3().with(Feature::Threads)),
                       .engine = ExecutionEngine::Compiled };
    config.cpuFeatures = features;
    config.observerPolls = polls;
    return Engine { std::move(config) };
}

/// compiledThreadsEngine() for the host's own CPU features.
[[nodiscard]] Engine compiledThreadsEngine(ObserverPolls polls)
{
    return compiledThreadsEngine(polls, isoline::api::HostCpuFeatureProbe {}.features());
}

/// A shared memory of one page that may grow to two, made by the host for @p engine.
[[nodiscard]] SharedMemory growableMemoryOf(Engine const& engine)
{
    auto created = SharedMemory::create(
        engine, MemoryType { .limits = { .min = 1, .max = 2 }, .sharing = isoline::binary::Sharing::Shared });
    REQUIRE(created.has_value());
    return std::move(*created);
}

/// The i32 result of calling @p name with @p args on a fresh store of @p engine instantiating @p module;
/// none when it trapped or failed. Safe to call from any thread: it asserts nothing.
[[nodiscard]] std::optional<uint32_t> resultOf(Engine const& engine,
                                               Module const& module,
                                               Imports const& imports,
                                               std::string_view name,
                                               std::vector<isoline::api::Value> const& args = {})
{
    auto const preparation = engine.prepareThread();
    if (!preparation)
        return std::nullopt;
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { engine, allocator };
    auto const instance = store.instantiate(module, imports);
    if (!instance)
        return std::nullopt;
    auto const outcome = callExport(*instance, name, args);
    if (!outcome)
        return std::nullopt;
    auto const* const words = std::get_if<std::vector<uint32_t>>(&*outcome);
    if (words == nullptr || words->size() != 1)
        return std::nullopt;
    return words->front();
}

/// The reader of AfterAtomic: it caches the bound with a plain load, tells the host it did (an atomic store
/// to 8), spins on an atomic load of the flag at 0, and then reads the grown page. Every reload the atomics
/// make happens before the grow, but the flag's.
constexpr auto AfterAtomic = std::string_view { R"((module (import "env" "mem" (memory 1 2 shared))
  (func (export "reader") (result i32) (local $spins i32)
    (drop (i32.load (i32.const 4)))
    (i32.atomic.store (i32.const 8) (i32.const 1))
    (block $seen
      (loop $wait
        (br_if $seen (i32.atomic.load (i32.const 0)))
        (local.set $spins (i32.add (local.get $spins) (i32.const 1)))
        (br_if $wait (i32.lt_u (local.get $spins) (i32.const 0x40000000)))))
    (i32.load (i32.const 65540)))
  (func (export "grower") (result i32)
    (drop (memory.grow (i32.const 1)))
    (i32.store (i32.const 65540) (i32.const 7))
    (i32.atomic.store (i32.const 0) (i32.const 1))
    (i32.const 0)))
)" };

/// The agents of AfterSchedulePoint: no atomic access at all, so only the polls at the loops' back-edges may
/// reload the reader's bound. The reader caches it, flags that it did (a plain store to 8), and spins on a
/// plain load of the flag at 0; the grower waits for the reader's flag, grows, writes the new page and sets
/// the flag.
constexpr auto AfterSchedulePoint = std::string_view { R"((module (import "env" "mem" (memory 1 2 shared))
  (func (export "reader") (result i32) (local $spins i32)
    (drop (i32.load (i32.const 4)))
    (i32.store (i32.const 8) (i32.const 1))
    (block $seen
      (loop $wait
        (br_if $seen (i32.load (i32.const 0)))
        (local.set $spins (i32.add (local.get $spins) (i32.const 1)))
        (br_if $wait (i32.lt_u (local.get $spins) (i32.const 0x100000)))))
    (i32.load (i32.const 65540)))
  (func (export "grower") (result i32) (local $spins i32)
    (block $ready
      (loop $wait
        (br_if $ready (i32.load (i32.const 8)))
        (local.set $spins (i32.add (local.get $spins) (i32.const 1)))
        (br_if $wait (i32.lt_u (local.get $spins) (i32.const 0x100000)))))
    (drop (memory.grow (i32.const 1)))
    (i32.store (i32.const 65540) (i32.const 7))
    (i32.store (i32.const 0) (i32.const 1))
    (i32.const 0)))
)" };

/// The value types whose read-modify-writes ContendedRmwText runs: the type, and how an i32 becomes one.
struct RmwTypeRow
{
    std::string_view type;  ///< i32 or i64.
    std::string_view widen; ///< The conversion of an i32 to it: none for i32.
};

/// The rows of ContendedRmwText.
constexpr auto RmwTypeRows = std::to_array<RmwTypeRow>({
    { .type = "i32", .widen = "" },
    { .type = "i64", .widen = "i64.extend_i32_u" },
});

/// How many agents contend for one word in CompiledThreads.contendedRmwRetriesUntilItStores, each owning a
/// bit of it; and how many rounds each runs in its first attempt.
constexpr auto ContendingAgents = uint32_t { 4 };
constexpr auto ContendedRounds = uint32_t { 1 } << 16;
/// How many contended runs a case makes at most before it calls the race not run
/// (contendedRmwRetriesUntilItStores). Each attempt runs twice the rounds of the one before (#202): a run
/// shorter than a time slice may finish on one CPU before another agent is scheduled, however many times it
/// is repeated, while one longer than the scheduler's slices is preempted, so the agents interleave on any
/// host that runs two threads at all, a starved or CPU-confined one included. The last attempt runs
/// ContendedRounds << 7 rounds, 2^23, a few seconds' work; a host that races early never runs it.
constexpr auto ContendedAttempts = uint32_t { 8 };

/// What `hammer` returns when the other agents never reached its start gate: no error count reaches it.
constexpr auto GateMissed = ~uint32_t { 0 };

/// The contended module's layout, a cache line each: the start gate's arrival flags, the word the agents
/// contend for, and the agents' interference counts, one i32 per agent in both.
constexpr auto GateOffset = uint32_t { 0 };
constexpr auto WordOffset = uint32_t { 64 };
constexpr auto InterferenceOffset = uint32_t { 128 };

/// The module of the contended read-modify-writes of @p row's type: `hammer`, given an agent's index, the
/// number of agents and a number of rounds, toggles the agent's own bit of the word at WordOffset by or, xor,
/// xor and and, each round, and checks each one's old value: the bit is clear before the or, set before the
/// first xor, clear before the second and set before the and, whatever the other agents did to their bits
/// meanwhile. It returns how many were not. A retry loop that let a failed compare-exchange (or a failed
/// store-exclusive) fall through stores nothing, so the agent's next access finds its bit as it was and
/// counts it; one that stored a stale word undid another agent's bit, which that agent counts.
/// No agent starts its rounds before every agent has arrived at the start gate (an arrival flag each at
/// GateOffset, stored and loaded, so that the gate holds whatever the read-modify-writes under test do), so
/// the rounds overlap whatever the threads' start-up costs; one that waits too long returns GateMissed. And
/// each agent stores at InterferenceOffset + 4 * agent how many of its old values were not the word its own
/// previous access left: each is another agent's store between two of its own, the race a retry edge exists
/// for, which the host can see where the retries themselves are not observable.
/// @param row The type.
/// @return The module's text.
[[nodiscard]] std::string contendedRmwTextOf(RmwTypeRow const& row)
{
    // An error when the old value's bit is set (BitWas::Clear expected) or clear (BitWas::Set expected).
    enum class BitWas : uint8_t
    {
        Clear,
        Set,
    };
    auto const step = [&](std::string_view operation, std::string_view operand, BitWas expected) {
        return std::format(
            "(local.set $old ({0}.atomic.rmw.{1} (i32.const {5}) {2}))\n"
            "      (local.set $errors (i32.add (local.get $errors) ({0}.{3} ({0}.and (local.get $old) "
            "(local.get $bit)){4})))\n"
            "      (local.set $interfered (i32.add (local.get $interfered) ({0}.ne (local.get $old) "
            "(local.get $after))))\n"
            "      (local.set $after ({0}.{1} (local.get $old) {2}))\n",
            row.type,
            operation,
            operand,
            expected == BitWas::Set ? "eqz" : "ne",
            expected == BitWas::Set ? std::string {} : std::format(" ({}.const 0)", row.type),
            WordOffset);
    };
    auto const inverted = std::format("({}.xor (local.get $bit) ({}.const -1))", row.type, row.type);
    return std::format(R"((module (import "env" "mem" (memory 1 1 shared))
  (func (export "hammer") (param $agent i32) (param $agents i32) (param $rounds i32) (result i32)
    (local $bit {0}) (local $old {0}) (local $after {0}) (local $errors i32) (local $interfered i32)
    (local $spins i32) (local $arrived i32) (local $other i32)
    (local.set $bit ({0}.shl ({0}.const 1) {1}))
    (i32.atomic.store (i32.add (i32.const {6}) (i32.shl (local.get $agent) (i32.const 2))) (i32.const 1))
    (block $open
      (loop $gate
        (local.set $arrived (i32.const 0))
        (local.set $other (i32.const 0))
        (loop $count
          (local.set $arrived (i32.add (local.get $arrived)
            (i32.atomic.load (i32.add (i32.const {6}) (i32.shl (local.get $other) (i32.const 2))))))
          (br_if $count (i32.lt_u (local.tee $other (i32.add (local.get $other) (i32.const 1))) (local.get $agents))))
        (br_if $open (i32.eq (local.get $arrived) (local.get $agents)))
        (local.set $spins (i32.add (local.get $spins) (i32.const 1)))
        (br_if $gate (i32.lt_u (local.get $spins) (i32.const 0x10000000))))
      (return (i32.const -1)))
    (loop $round
      {2}      {3}      {4}      {5}      (br_if $round (local.tee $rounds (i32.sub (local.get $rounds) (i32.const 1)))))
    (i32.atomic.store (i32.add (i32.const {7}) (i32.shl (local.get $agent) (i32.const 2)))
                      (local.get $interfered))
    (local.get $errors)))
)",
                       row.type,
                       row.widen.empty() ? std::string { "(local.get $agent)" }
                                         : std::format("({} (local.get $agent))", row.widen),
                       step("or", "(local.get $bit)", BitWas::Clear),
                       step("xor", "(local.get $bit)", BitWas::Set),
                       step("xor", "(local.get $bit)", BitWas::Clear),
                       step("and", inverted, BitWas::Set),
                       GateOffset,
                       InterferenceOffset);
}

/// The program of a scheduled agent: calls @p name on a store the scheduler serializes, and observes its
/// result, or nothing when it trapped.
[[nodiscard]] AgentProgram scheduledCallOf(Engine const& engine,
                                           Module const& module,
                                           Imports const& imports,
                                           std::string_view name)
{
    return AgentProgram { [&engine, &module, &imports, name](InterleavingScheduler& scheduler) {
        auto observation = AgentObservation {};
        auto const preparation = engine.prepareThread();
        if (!preparation)
            return observation;
        auto allocator = HeapMemoryAllocator {};
        auto store = Store { engine, allocator, scheduledBy(scheduler) };
        scheduler.enlist(store.interrupter());
        auto const instance = store.instantiate(module, imports);
        if (!instance)
            return observation;
        auto const outcome = callExport(*instance, name, {});
        if (auto const* const words = outcome ? std::get_if<std::vector<uint32_t>>(&*outcome) : nullptr)
            std::ranges::copy(*words, std::back_inserter(observation.values));
        return observation;
    } };
}

} // namespace

TEST_CASE("CompiledThreads.boundReloadedAfterAtomic", "[threading][atomics]")
{
    // On real threads, without the observer's polls: the reader's atomic load that sees the grower's flag
    // reloads the bound, so its next plain load reaches the page grown after it cached the bound.
    if (!isoline::execution::hostRunsCompiledCode())
        SKIP("no compiled backend runs code on this host");
    auto const engine = compiledThreadsEngine(ObserverPolls::Omitted);
    auto const module = loadText(engine, AfterAtomic);
    auto memory = growableMemoryOf(engine);
    auto const imports = importsOf(memory);

    auto readerResult = std::optional<uint32_t> {};
    auto reader = std::thread { [&] { readerResult = resultOf(engine, module, imports, "reader"); } };
    // Grow only once the reader has cached the one-page bound; on a missed deadline, release the reader with
    // the flag alone, so that it fails rather than spinning on.
    auto const giveUp = std::chrono::steady_clock::now() + Deadline;
    auto cached = false;
    while (!cached && std::chrono::steady_clock::now() < giveUp)
    {
        cached = memory.atomicLoad<uint32_t>(8).value_or(0) == 1;
        std::this_thread::yield();
    }
    auto const growerResult =
        cached ? resultOf(engine, module, imports, "grower") : std::optional<uint32_t> {};
    if (!cached)
        std::ignore = memory.atomicStore<uint32_t>(0, 1);
    reader.join();

    REQUIRE(cached);
    CHECK(growerResult == 0U);
    CHECK(memory.sizeBytes() == uint64_t { 2 } * 65'536);
    CHECK(readerResult == Grown);
}

TEST_CASE("CompiledThreads.boundReloadedAfterSchedulePoint", "[threading]")
{
    // Under the scheduler, with the observer's polls emitted: the reader parks at its loop's back-edge while
    // the grower grows and writes the new page, and reads it once it runs again, without trapping, as the
    // interpreters do. Its loop makes no atomic access and no memory.size, so the schedule-point poll is what
    // reloads the bound. Every seed reaches it: the grower waits for the reader's cached bound.
    if (!isoline::execution::hostRunsCompiledCode())
        SKIP("no compiled backend runs code on this host");
    auto const engine = compiledThreadsEngine(ObserverPolls::Emitted);
    auto const module = loadText(engine, AfterSchedulePoint);
    for (auto const seed: std::views::iota(uint64_t { 0 }, uint64_t { 16 }))
    {
        auto memory = growableMemoryOf(engine);
        auto const imports = importsOf(memory);
        auto const programs =
            std::to_array<AgentProgram>({ scheduledCallOf(engine, module, imports, "reader"),
                                          scheduledCallOf(engine, module, imports, "grower") });
        auto scheduler =
            InterleavingScheduler { seed, ScheduleChoice::Seeded, static_cast<uint32_t>(programs.size()) };
        auto const observed = scheduler.run(programs, Deadline);
        INFO("seed " << seed);
        REQUIRE(observed.has_value());
        CHECK((*observed)[1].values == std::vector<uint64_t> { 0 });
        CHECK(memory.sizeBytes() == uint64_t { 2 } * 65'536);
        CHECK((*observed)[0].values == std::vector<uint64_t> { Grown });
    }
}

TEST_CASE("CompiledThreads.contendedRmwRetriesUntilItStores", "[threading][atomics]")
{
    // Task 16's review, M1: an and, or or xor whose old value is used has no single instruction on x86-64
    // (a lock cmpxchg loop) nor on arm64 without LSE (an LL/SC loop), and their retry edges run only when
    // another thread wins the race. ContendingAgents real threads hammer one word, each its own bit, on
    // every CPU feature set the host has (arm64 with LSE runs the LL/SC loops too, without it): none ever
    // finds its bit other than it left it, and the word ends clear. The in-guest start gate makes the rounds
    // overlap, and the agents must have seen one another's stores between two of their own: the race is run,
    // not left to how quickly the threads happened to start.
    if (!isoline::execution::hostRunsCompiledCode())
        SKIP("no compiled backend runs code on this host");
    for (auto const& set: compiledFeatureSetsOf(isoline::api::HostCpuFeatureProbe {}.features()))
        for (auto const& row: RmwTypeRows)
        {
            INFO(set.name << ", " << row.type);
            auto const engine = compiledThreadsEngine(ObserverPolls::Omitted, set.features);
            auto const module = loadText(engine, contendedRmwTextOf(row));
            // One run on a fresh memory: the agents' interference, summed. Every run must keep every bit and
            // leave the word clear.
            auto const run = [&](uint32_t rounds) {
                auto memory = isoline::testing::threads::sharedMemoryOf(engine);
                auto const imports = importsOf(memory);
                auto errors = std::vector<std::optional<uint32_t>>(ContendingAgents);
                {
                    auto agents = std::vector<std::thread> {};
                    for (auto const agent: std::views::iota(0U, ContendingAgents))
                        agents.emplace_back([&, agent] {
                            errors[agent] = resultOf(engine,
                                                     module,
                                                     imports,
                                                     "hammer",
                                                     { isoline::api::I32 { agent },
                                                       isoline::api::I32 { ContendingAgents },
                                                       isoline::api::I32 { rounds } });
                        });
                    for (auto& agent: agents)
                        agent.join();
                }
                // Retries happen inside the compiled loops, where neither the guest nor the host sees them;
                // what both see is another agent's store between two of an agent's own, without which no
                // retry edge could run. Native arm64's LL/SC loops show few (tens in 2^18 accesses: one core
                // keeps the line for long stretches), so the case asks it of the agents together, not of
                // each.
                auto interfered = uint64_t { 0 };
                for (auto const agent: std::views::iota(0U, ContendingAgents))
                {
                    auto const seen =
                        memory.atomicLoad<uint32_t>(InterferenceOffset + (agent * sizeof(uint32_t)))
                            .value_or(0);
                    INFO("agent " << agent << ", interfered " << seen << " times");
                    REQUIRE(errors[agent].has_value());
                    REQUIRE(*errors[agent] != GateMissed);
                    CHECK(*errors[agent] == 0U);
                    interfered += seen;
                }
                CHECK(memory.atomicLoad<uint64_t>(WordOffset) == uint64_t { 0 });
                return interfered;
            };
            // A loaded host may run a whole round of 2^16 accesses within one agent's time slice, after the
            // gate but before the others are scheduled: then no agent sees another's store, and nothing
            // raced. The run is repeated until one races, each attempt twice as long as the last, so that
            // one outlasts the slices of a starved or CPU-confined host (#202).
            auto interfered = uint64_t { 0 };
            for (auto const attempt: std::views::iota(0U, ContendedAttempts))
            {
                auto const rounds = ContendedRounds << attempt;
                INFO("attempt " << attempt << ", " << rounds << " rounds");
                interfered = run(rounds);
                if (interfered > 0U)
                    break;
            }
            CHECK(interfered > 0U);
        }
}
