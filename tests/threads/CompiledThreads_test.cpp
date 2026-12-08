// SPDX-License-Identifier: Apache-2.0
//
// Compiled code keeps a shared memory's bound across accesses, and reloads it wherever another agent's grow
// may have become visible (P21 Task 15, D4): after an atomic access, and after a schedule-point poll when the
// observer's polls are emitted. Each case caches the bound at one page, lets another agent grow the memory
// and write the new page, and then reads that page: a stale bound traps, a reloaded one reads the value.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "InterleavingScheduler.hpp"
#include "ScheduledGuests.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/api/SharedMemory.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/compiler/ObserverPolls.hpp>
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
using isoline::testing::AgentObservation;
using isoline::testing::AgentProgram;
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

/// The compiled engine with threads, explicit bounds checks, and the observer's polls @p polls.
[[nodiscard]] Engine compiledThreadsEngine(ObserverPolls polls)
{
    auto config =
        EngineConfig { .features = isoline::api::compiledPart(FeatureSet::wasm3().with(Feature::Threads)),
                       .engine = ExecutionEngine::Compiled };
    config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
    config.observerPolls = polls;
    return Engine { std::move(config) };
}

/// A shared memory of one page that may grow to two, made by the host for @p engine.
[[nodiscard]] SharedMemory growableMemoryOf(Engine const& engine)
{
    auto created = SharedMemory::create(
        engine, MemoryType { .limits = { .min = 1, .max = 2 }, .sharing = isoline::binary::Sharing::Shared });
    REQUIRE(created.has_value());
    return std::move(*created);
}

/// The i32 result of calling @p name on a fresh store of @p engine instantiating @p module; none when it
/// trapped or failed. Safe to call from any thread: it asserts nothing.
[[nodiscard]] std::optional<uint32_t> resultOf(Engine const& engine,
                                               Module const& module,
                                               Imports const& imports,
                                               std::string_view name)
{
    auto const preparation = engine.prepareThread();
    if (!preparation)
        return std::nullopt;
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { engine, allocator };
    auto const instance = store.instantiate(module, imports);
    if (!instance)
        return std::nullopt;
    auto const outcome = callExport(*instance, name, {});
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
