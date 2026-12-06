// SPDX-License-Identifier: Apache-2.0
#include "ThreadsLanes.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

namespace isoline::fuzz
{

namespace
{

    /// Compares Wasmtime's answer for one agent with the reference's (T2s): results and traps only.
    [[nodiscard]] std::expected<void, differential::Divergence> compareWithWasmtime(
        differential::WasmtimeOracle const& oracle,
        ThreadsModule const& program,
        differential::AgentObservation const& expected)
    {
        auto const arguments = std::to_array<runtime::Value>({ runtime::I32 { 0 } });
        auto const answer = oracle.call(program.bytes, ThreadsAgentExport, arguments);
        if (!answer)
        {
            // Wasmtime's own limits and timeouts are tolerated, as the corpus replay tolerates them. Every
            // program of the lane is eligible by construction, so an ineligible one is the harness's fault.
            auto const fault = differential::OracleErrorRows[std::to_underlying(answer.error().kind)].fault;
            if (fault == differential::OracleFault::Tolerated
                && answer.error().kind != differential::OracleErrorKind::Ineligible)
                return {};
            return std::unexpected { differential::Divergence { .participant = "wasmtime",
                                                                .field = "oracle",
                                                                .expected = "an answer",
                                                                .actual = answer.error().detail } };
        }
        auto outcome = differential::CallOutcome {};
        if (expected.trap)
            outcome = runtime::Abrupt { runtime::Trap { *expected.trap } };
        else
        {
            auto values = std::vector<runtime::Value> {};
            for (auto const result: expected.results)
                values.emplace_back(runtime::I64 { result });
            outcome = std::move(values);
        }
        if (differential::agreesWithOracle(*answer, outcome))
            return {};
        return std::unexpected { differential::Divergence { .participant = "wasmtime",
                                                            .field = "agent 0 outcome",
                                                            .expected = differential::describe(outcome),
                                                            .actual = differential::describe(*answer) } };
    }

} // namespace

std::optional<ThreadsLane> threadsLaneNamed(std::string_view name) noexcept
{
    auto const row = std::ranges::find(ThreadsLanes, name, &ThreadsLaneRow::name);
    if (row == ThreadsLanes.end())
        return std::nullopt;
    return row->lane;
}

ThreadsShape threadsShapeFor(ThreadsLaneRow const& row, uint64_t seed) noexcept
{
    return row.shapes[(seed >> 32U) % row.shapes.size()];
}

std::expected<void, differential::Divergence> runThreadsProgram(
    ThreadsLaneRow const& row,
    ThreadsModule const& program,
    uint64_t seed,
    std::span<differential::ThreadsParticipant const> participants,
    ThreadsOracles const& oracles,
    std::chrono::milliseconds deadline)
{
    auto const threadsProgram = differential::ThreadsProgram { .text = program.text,
                                                               .bytes = program.bytes,
                                                               .agents = program.agents };
    auto const config = differential::ThreadsRunConfig {
        .execution = row.execution, .mode = row.mode, .seed = seed, .deadline = deadline
    };
    auto const mask = row.fields();
    auto const expected = differential::observeThreads(participants.front(), threadsProgram, config);
    if (expected.failure == differential::RunFailure::Harness)
        return std::unexpected { differential::Divergence { .participant =
                                                                std::string { participants.front().name },
                                                            .field = "harness",
                                                            .expected = "a run",
                                                            .actual = program.text } };
    for (auto const& participant: participants.subspan(1))
        if (auto divergence = differential::compareThreads(
                expected,
                differential::observeThreads(participant, threadsProgram, config),
                mask,
                participant.name))
            return std::unexpected { std::move(*divergence) };
    if (row.lane == ThreadsLane::T2s && oracles.singleAgent != nullptr)
        return compareWithWasmtime(*oracles.singleAgent, program, expected.agents.front());
    if (row.lane == ThreadsLane::T2 && oracles.agents != nullptr)
    {
        auto const answer = oracles.agents->run(threadsProgram, seed);
        if (!answer)
        {
            // Its own deadline, and a kill on a loaded machine, are tolerated as T2s tolerates Wasmtime's.
            if (answer.error().fault() == differential::OracleFault::Tolerated)
                return {};
            return std::unexpected { differential::Divergence { .participant = "wasmtime-threads-runner",
                                                                .field = "runner",
                                                                .expected = "an answer",
                                                                .actual = answer.error().detail } };
        }
        if (auto divergence = differential::compareThreads(expected,
                                                           answer->reconciledWith(expected),
                                                           differential::wasmtimeThreadsFields(),
                                                           "wasmtime-threads-runner"))
            return std::unexpected { std::move(*divergence) };
    }
    return {};
}

std::expected<void, differential::Divergence> runThreadsLane(DifferentialInput const& input,
                                                             ThreadsLaneRow const& row,
                                                             ThreadsOracles const& oracles,
                                                             std::chrono::milliseconds deadline)
{
    auto const program = generateThreadsModule(input.moduleEntropy, threadsShapeFor(row, input.seed));
    auto const participants = differential::threadsParticipants();
    return runThreadsProgram(row, program, input.seed, participants, oracles, deadline);
}

} // namespace isoline::fuzz
