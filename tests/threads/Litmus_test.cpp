// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <deque>
#include <format>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <vector>

#include "InterleavingScheduler.hpp"
#include "Litmus.hpp"
#include "ScheduledGuests.hpp"
#include <isoline/api/Types.hpp>

using isoline::api::HeapMemoryAllocator;
using isoline::api::Instance;
using isoline::api::Store;
using isoline::testing::AgentObservation;
using isoline::testing::AgentProgram;
using isoline::testing::InterleavingScheduler;
using isoline::testing::LitmusAgent;
using isoline::testing::litmusRows;
using isoline::testing::ScheduleChoice;
using isoline::testing::threads::callExport;
using isoline::testing::threads::CallOutcome;
using isoline::testing::threads::importsOf;
using isoline::testing::threads::loadText;
using isoline::testing::threads::scheduledBy;
using isoline::testing::threads::sharedMemoryOf;
using isoline::testing::threads::threadsEngine;

namespace
{

/// How long one interleaving may take: far beyond any.
constexpr auto RunDeadline = std::chrono::milliseconds { 60'000 };

/// The module of a litmus agent: its body as `run`, on env.mem, its slot at 0.
[[nodiscard]] std::string moduleTextOf(LitmusAgent const& agent)
{
    auto results = std::string {};
    for ([[maybe_unused]] auto const result: std::views::iota(0U, agent.results))
        results += " i32";
    return std::format(R"((module (import "env" "mem" (memory 1 1 shared))
        (func (export "run") {} (local $slot i32) {})))",
                       agent.results == 0 ? std::string {} : std::format("(result{})", results),
                       agent.body);
}

} // namespace

TEST_CASE("Litmus.exhaustiveOutcomesEqualScSet", "[threading][atomics]")
{
    // Every interleaving of every row's agents, on the reference engine, whose atomics are sequentially
    // consistent: the outcomes seen are exactly the ones SC allows. None forbidden shows, and every allowed
    // one does, so the scheduler explores every interleaving its schedule points give.
    auto const engine = threadsEngine();
    for (auto const& row: litmusRows())
    {
        DYNAMIC_SECTION(row.name)
        {
            auto const agentCount = static_cast<uint32_t>(row.agents.size());
            auto scheduler = InterleavingScheduler { 0, ScheduleChoice::Exhaustive, agentCount };
            auto memory = sharedMemoryOf(engine);
            auto const imports = importsOf(memory);
            // The agents' stores are made once and serve every interleaving; only the memory starts over.
            auto allocator = HeapMemoryAllocator {};
            auto stores = std::deque<Store> {};
            auto instances = std::vector<Instance> {};
            for (auto const& agent: row.agents)
            {
                auto& store = stores.emplace_back(engine, allocator, scheduledBy(scheduler));
                auto instance = store.instantiate(loadText(engine, moduleTextOf(agent)), imports);
                REQUIRE(instance.has_value());
                instances.push_back(*instance);
            }
            auto programs = std::vector<AgentProgram> {};
            for (auto const agent: std::views::iota(std::size_t { 0 }, row.agents.size()))
                programs.push_back(AgentProgram { [&, agent](InterleavingScheduler& running) {
                    running.enlist(stores[agent].interrupter());
                    auto observation = AgentObservation {};
                    auto const outcome = callExport(instances[agent], "run");
                    if (auto const* const words =
                            outcome ? std::get_if<std::vector<uint32_t>>(&*outcome) : nullptr)
                        observation.values.assign(words->begin(), words->end());
                    return observation;
                } });

            auto seen = std::set<std::vector<uint32_t>> {};
            auto interleavings = 0;
            while (!scheduler.exhausted())
            {
                for (auto const address: { isoline::testing::LitmusX, isoline::testing::LitmusY })
                    REQUIRE(memory.atomicStore<uint32_t>(address, 0).has_value());
                auto const observed = scheduler.run(programs, RunDeadline);
                REQUIRE(observed.has_value());
                auto outcome = std::vector<uint32_t> {};
                for (auto const& observation: *observed)
                    for (auto const value: observation.values)
                        outcome.push_back(static_cast<uint32_t>(value));
                for (auto const address: row.finalWords)
                {
                    auto const word = memory.atomicLoad<uint32_t>(address);
                    REQUIRE(word.has_value());
                    outcome.push_back(*word);
                }
                seen.insert(std::move(outcome));
                ++interleavings;
            }
            INFO(row.name << ": " << interleavings << " interleavings");
            CHECK(seen == row.allowed);
        }
    }
}
