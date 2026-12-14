// SPDX-License-Identifier: Apache-2.0
//
// The async call benchmark's runs (P12 D20): every scenario does the same work on every engine, so that what
// measure.py counts per call is the cost of the call's shape, never a different answer.

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <set>
#include <string>
#include <string_view>

#include "AsyncCallBenchmark.hpp"
#include "ExtensionBenchmark.hpp"
#include <isoline/fiber/testing/SystemFiberStacks.hpp>

using isoline::benchmarks::component::AsyncGuestShape;
using isoline::benchmarks::component::AsyncRunConfig;
using isoline::benchmarks::component::AsyncScenario;
using isoline::benchmarks::component::AsyncScenarios;
using isoline::benchmarks::component::Engines;
using isoline::benchmarks::component::HostSettles;
using isoline::benchmarks::component::rowNamed;
using isoline::benchmarks::component::runAsyncScenario;

namespace
{
/// The checksum of @p iterations calls, written out here and not read from the benchmark: the guest keeps a
/// running total to which each call adds 42 (an argument of 41 and one more), and returns it, so that the
/// k-th call returns 42 k and N calls sum to 42 N (N + 1) / 2.
[[nodiscard]] constexpr uint64_t expectedChecksum(uint64_t iterations) noexcept
{
    return uint64_t { 42 } * iterations * (iterations + 1) / 2;
}

static_assert(expectedChecksum(0) == 0);
static_assert(expectedChecksum(1) == 42);
static_assert(expectedChecksum(3) == 42 + 84 + 126);
} // namespace

TEST_CASE("AsyncCallBenchmark.scenariosAgree")
{
    // Every scenario does its part on every call, on every engine: the k-th call returns 42 k.
    isoline::fiber::testing::requireFiberBackends();
    constexpr auto Iterations = uint32_t { 5 };
    for (auto const& engine: Engines)
        for (auto const& scenario: AsyncScenarios)
        {
            INFO(engine.name << " " << scenario.name);
            auto const checksum =
                runAsyncScenario(scenario.scenario, engine.engine, Iterations, AsyncRunConfig {});
            if (!checksum)
                FAIL(checksum.error());
            CHECK(*checksum == expectedChecksum(Iterations));
        }
}

TEST_CASE("AsyncCallBenchmark.runCountsItsIterations")
{
    // The checksum grows with the calls, so that measure.py's run at W + N and its run at W are told apart;
    // a run of none only loads and instantiates.
    isoline::fiber::testing::requireFiberBackends();
    for (auto const& scenario: AsyncScenarios)
    {
        INFO(scenario.name);
        auto const none = runAsyncScenario(
            scenario.scenario, isoline::api::ExecutionEngine::Interpreter, 0, AsyncRunConfig {});
        auto const three = runAsyncScenario(
            scenario.scenario, isoline::api::ExecutionEngine::Interpreter, 3, AsyncRunConfig {});
        REQUIRE(none.has_value());
        REQUIRE(three.has_value());
        CHECK(*none == 0);
        CHECK(*three == expectedChecksum(3));
    }
}

TEST_CASE("AsyncCallBenchmark.tablesNameTheirRows")
{
    // measure.py names a run by its scenario's name: each names one row, and the sync export is the first,
    // the one the report divides by.
    auto names = std::set<std::string_view> {};
    for (auto const& row: AsyncScenarios)
    {
        CHECK(names.insert(row.name).second);
        auto const found = rowNamed(AsyncScenarios, row.name);
        REQUIRE(found.has_value());
        CHECK(found->scenario == row.scenario);
    }
    CHECK(AsyncScenarios.front().scenario == isoline::benchmarks::component::AsyncScenario::SyncExport);
    CHECK_FALSE(rowNamed(AsyncScenarios, "no-such-scenario").has_value());
}

TEST_CASE("AsyncCallBenchmark.probeRefusesAHostThatSettlesAtTheNextTurn")
{
    // `relay` calls a host import that settles in deferred work: the guest's sync lower has to wait, so the
    // loop runs a turn before the call returns, which "at once" forbids.
    isoline::fiber::testing::requireFiberBackends();
    auto const checksum = runAsyncScenario(AsyncScenario::AsyncHostImportResolvesAtOnce,
                                           isoline::api::ExecutionEngine::Interpreter,
                                           3,
                                           AsyncRunConfig { .hostSettles = HostSettles::AtNextTurn });
    REQUIRE_FALSE(checksum.has_value());
    CHECK(checksum.error().contains("needed a turn"));
}

TEST_CASE("AsyncCallBenchmark.probeRefusesAGuestThatSuspends")
{
    // An async export that yields to the loop and finishes in its callback has not returned when callAsync()
    // does.
    isoline::fiber::testing::requireFiberBackends();
    for (auto const scenario:
         { AsyncScenario::AsyncExportReturnsAtOnce, AsyncScenario::AsyncExportCalledDirectly })
    {
        auto const checksum = runAsyncScenario(scenario,
                                               isoline::api::ExecutionEngine::Interpreter,
                                               3,
                                               AsyncRunConfig { .guestShape = AsyncGuestShape::YieldsOnce });
        REQUIRE_FALSE(checksum.has_value());
        CHECK(checksum.error().contains("did not return at once"));
    }
}

TEST_CASE("AsyncCallBenchmark.probeLeavesTheScenariosThatDoNotSuspendAlone")
{
    // The shapes only touch what a scenario uses: the sync export has no async part to suspend, and the
    // async ones do not call the host.
    isoline::fiber::testing::requireFiberBackends();
    auto const synced = runAsyncScenario(
        AsyncScenario::SyncExport,
        isoline::api::ExecutionEngine::Interpreter,
        3,
        AsyncRunConfig { .hostSettles = HostSettles::AtNextTurn, .guestShape = AsyncGuestShape::YieldsOnce });
    REQUIRE(synced.has_value());
    CHECK(*synced == expectedChecksum(3));
}
