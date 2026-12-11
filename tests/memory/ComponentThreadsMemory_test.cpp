// SPDX-License-Identifier: Apache-2.0
//
// What the async runtime core's tables allocate as they grow (P12 Task 4b): a guest controls how many tasks
// and threads a store holds, so each table grows geometrically, never by one element per insertion, and a
// thread refused for want of host memory gives its fiber stack back with its charge. Measured by the
// replaced global operator new (AllocationCounter.cpp); nothing is asserted under a limit, as an assertion
// allocates.

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <new>
#include <ranges>
#include <tuple>
#include <vector>

#include "AllocationCounter.hpp"
#include <isoline/component/runtime/CallSides.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/runtime/testing/SchedulerFixtures.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>

using isoline::component::runtime::CallError;
using isoline::component::runtime::TaskExclusivity;
using isoline::component::runtime::TaskTable;
using isoline::component::runtime::Thread;
using isoline::component::runtime::ThreadIndexTable;
using isoline::component::runtime::testing::SchedulerHarness;
using isoline::component::runtime::testing::SchedulerHarnessOptions;
using isoline::component::runtime::testing::TestReserveBytes;
using isoline::testing::AllocationLimit;
using isoline::testing::AllocationScope;

namespace
{

/// A thread entry that returns at once.
[[nodiscard]] std::expected<void, CallError> returnAtOnce(Thread& /*self*/)
{
    return {};
}

/// What one createThread() under an allocation limit came to.
enum class Creation : uint8_t
{
    Refused, ///< An allocation was refused (std::bad_alloc).
    Made,    ///< The thread was made.
    Trapped, ///< It was refused with a trap.
};

} // namespace

TEST_CASE("ComponentThreadsMemory.taskTableGrowsGeometrically")
{
    // Growing the table by one element per task would copy it whole each time: quadratic bytes in all.
    constexpr auto Tasks = uint32_t { 4096 };
    auto tasks = TaskTable {};
    auto const scope = AllocationScope {};
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, Tasks))
        std::ignore = tasks.begin(0, TaskExclusivity::Shared);
    auto const allocated = scope.allocatedBytes();
    INFO("allocated " << allocated << " bytes for " << Tasks << " tasks");
    CHECK(allocated < std::size_t { Tasks } * 256);
}

TEST_CASE("ComponentThreadsMemory.threadsGrowGeometrically")
{
    isoline::fiber::testing::requireFiberBackends();
    constexpr auto Threads = uint32_t { 2048 };
    constexpr auto Sample = uint32_t { 64 };
    auto harness = SchedulerHarness { SchedulerHarnessOptions { .maxThreads = Threads } };
    auto threads = std::vector<Thread*> {};
    threads.reserve(Threads);
    // What a thread costs, measured on the first few, where the scheduler's table is still small.
    auto sampled = std::size_t { 0 };
    {
        auto const scope = AllocationScope {};
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, Sample))
            threads.push_back(&harness.thread(returnAtOnce));
        sampled = scope.allocatedBytes();
    }
    auto const perThread = sampled / Sample;
    auto rest = std::size_t { 0 };
    {
        auto const scope = AllocationScope {};
        for ([[maybe_unused]] auto const index: std::views::iota(Sample, Threads))
            threads.push_back(&harness.thread(returnAtOnce));
        rest = scope.allocatedBytes();
    }
    INFO("a thread costs " << perThread << " bytes; " << Threads - Sample << " more cost " << rest);
    CHECK(rest < 2 * std::size_t { Threads - Sample } * perThread);

    // An instance's thread table, the same.
    auto table = ThreadIndexTable { Threads };
    auto const scope = AllocationScope {};
    for (auto* const thread: threads)
        std::ignore = table.add(*thread);
    auto const indexed = scope.allocatedBytes();
    INFO("indexing " << Threads << " threads allocated " << indexed << " bytes");
    CHECK(indexed < std::size_t { Threads } * 64);
    for (auto* const thread: threads)
        table.remove(*thread);
}

TEST_CASE("ComponentThreadsMemory.refusedThreadGivesItsStackBack")
{
    // Every allocation createThread() makes refused in turn: each refusal leaves no thread and charges only
    // the stacks the pool keeps, never a stack that went nowhere.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = SchedulerHarness {};
    auto& task = harness.tasks().begin(0, TaskExclusivity::Shared);
    // A stack in the pool first, so that no budget is spent on mapping one and the sweep reaches every
    // allocation of the thread itself.
    REQUIRE(harness.scheduler().resume(harness.thread(returnAtOnce)).has_value());
    REQUIRE(harness.pool().pooled() == 1);
    auto refusals = 0;
    for (auto const step: std::views::iota(std::size_t { 0 }, std::size_t { 1 } << 13))
    {
        auto const budget = step * 8;
        auto creation = Creation::Refused;
        try
        {
            auto const limit = AllocationLimit { budget };
            auto made = harness.scheduler().createThread(task, returnAtOnce);
            creation = made ? Creation::Made : Creation::Trapped;
        }
        catch (std::bad_alloc const&)
        {
            creation = Creation::Refused;
        }
        REQUIRE(creation != Creation::Trapped);
        if (creation == Creation::Made)
            break;
        ++refusals;
        INFO("refused under a budget of " << budget << " bytes");
        REQUIRE(harness.scheduler().liveThreads() == 0);
        REQUIRE(harness.budget().charged() == harness.pool().pooled() * TestReserveBytes);
    }
    CHECK(refusals > 0);
    CHECK(harness.scheduler().liveThreads() == 1);
}
