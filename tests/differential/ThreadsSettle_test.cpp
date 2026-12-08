// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "ThreadsSettle.hpp"

using isoline::differential::AgentObservation;
using isoline::differential::RunFailure;
using isoline::differential::settleThreadsRun;

namespace
{

/// Which of a row's two agents started: a missing one is a thread that could not start.
enum class Agents : uint8_t
{
    BothStarted,
    SecondMissing,
};

/// One row: how the run ended, which agents started, and the failure it settles to.
struct SettleRow
{
    RunFailure ended;   ///< How the runner saw the run end.
    Agents agents;      ///< Which agents started.
    RunFailure settled; ///< The failure the lanes see.
};

/// Every ending, with and without a missing agent: a missing agent is the harness's whatever the ending.
constexpr auto SettleRows = std::to_array<SettleRow>({
    { .ended = RunFailure::None, .agents = Agents::BothStarted, .settled = RunFailure::None },
    { .ended = RunFailure::Deadlock, .agents = Agents::BothStarted, .settled = RunFailure::Deadlock },
    { .ended = RunFailure::Deadline, .agents = Agents::BothStarted, .settled = RunFailure::Deadline },
    { .ended = RunFailure::Harness, .agents = Agents::BothStarted, .settled = RunFailure::Harness },
    { .ended = RunFailure::None, .agents = Agents::SecondMissing, .settled = RunFailure::Harness },
    { .ended = RunFailure::Deadlock, .agents = Agents::SecondMissing, .settled = RunFailure::Harness },
    { .ended = RunFailure::Deadline, .agents = Agents::SecondMissing, .settled = RunFailure::Harness },
    { .ended = RunFailure::Harness, .agents = Agents::SecondMissing, .settled = RunFailure::Harness },
});

} // namespace

TEST_CASE("ThreadsRunner.anAgentThatNeverStartedFailsTheHarnessHoweverTheRunEnded")
{
    auto const first = AgentObservation { .trap = std::nullopt, .results = { 1, 2, 3, 4, 5 }, .steps = 7 };
    for (auto const& row: SettleRows)
    {
        INFO("ended " << static_cast<int>(row.ended) << ", agents " << static_cast<int>(row.agents));
        auto const calls = std::vector<std::optional<AgentObservation>> {
            first,
            row.agents == Agents::BothStarted ? std::optional { first } : std::nullopt,
        };
        auto const [observations, failure] = settleThreadsRun(calls, row.ended);
        CHECK(failure == row.settled);
        // Every agent keeps its place: the one that ran its observation, a missing one the default.
        REQUIRE(observations.size() == calls.size());
        CHECK(observations[0] == first);
        CHECK(observations[1] == calls[1].value_or(AgentObservation {}));
    }
}
