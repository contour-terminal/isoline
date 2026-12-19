// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "ThreadsObservation.hpp"

// How a threads run's ending and its agents' calls settle into what the lanes compare: the decision the
// runner (ThreadsRunner.cpp) makes once its threads are joined, kept apart from them so it is table-tested
// without a thread.

namespace isoline::differential
{

/// The agents' observations of a run that ended as @p failure says, one per call of @p calls, nothing where
/// an agent's thread did not start. A run with such an agent failed the harness (RunFailure::Harness),
/// whatever the others did and however the run ended: the deadline or deadlock that follows (the others
/// waiting on the missing agent) is its consequence, not an engine's.
/// @param calls Each agent's observation, by agent index; none where its thread did not start.
/// @param failure How the run ended.
/// @return The observations, a default one for each missing agent, and the run's failure.
[[nodiscard]] inline std::pair<std::vector<AgentObservation>, RunFailure> settleThreadsRun(
    std::span<std::optional<AgentObservation> const> calls, RunFailure failure)
{
    auto observations = std::vector<AgentObservation> {};
    observations.reserve(calls.size());
    for (auto const& call: calls)
    {
        if (!call)
            failure = RunFailure::Harness;
        observations.push_back(call.value_or(AgentObservation {}));
    }
    return { std::move(observations), failure };
}

} // namespace isoline::differential
