// SPDX-License-Identifier: Apache-2.0
#include "ThreadsLanes.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "FuzzRowOptions.hpp"
#include <isoline/runtime/AtomicTrapOrder.hpp>

namespace isoline::fuzz
{

namespace
{

    /// Whether the atomic instructions of @p use check that their memory is shared before they check bounds.
    [[nodiscard]] constexpr bool checksSharingBeforeBounds(runtime::AtomicAddressUse use) noexcept
    {
        auto const order = runtime::AtomicTrapOrderTable[std::to_underlying(use)].order();
        auto const sharing = std::ranges::find(order, runtime::AtomicCheck::Sharing);
        return sharing != order.end() && std::ranges::find(order, runtime::AtomicCheck::Bounds) > sharing;
    }

    // Only a wait checks sharing, so ExpectedSharedMemory names a wait; and it does so before bounds, where
    // Wasmtime checks bounds first (AtomicTrapOrder.hpp): the one difference isWaitTrapOrderDivergence() lets
    // by.
    static_assert(checksSharingBeforeBounds(runtime::AtomicAddressUse::Wait));
    static_assert(std::ranges::none_of(runtime::AtomicTrapOrderTable,
                                       [](runtime::AtomicTrapOrderRow const& row) {
                                           return row.use != runtime::AtomicAddressUse::Wait
                                                  && std::ranges::contains(row.order(),
                                                                           runtime::AtomicCheck::Sharing);
                                       }));

    /// Whether Wasmtime's @p answer differs from Isoline's @p expected trap only in the documented order of a
    /// wait's checks: a wait on @p program's unshared memory, out of bounds too, traps ExpectedSharedMemory
    /// in Isoline and out of bounds in Wasmtime. Nothing broader is tolerated.
    [[nodiscard]] bool isWaitTrapOrderDivergence(ThreadsModule const& program,
                                                 differential::AgentObservation const& expected,
                                                 differential::OracleResult const& answer) noexcept
    {
        auto const* const trap = std::get_if<differential::OracleTrap>(&answer);
        return program.sharing == binary::Sharing::Unshared
               && expected.trap == runtime::TrapCode::ExpectedSharedMemory && trap != nullptr
               && std::ranges::contains(trap->codes, runtime::TrapCode::OutOfBoundsMemoryAccess);
    }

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
            // Wasmtime's own limits and timeouts are tolerated, as the corpus replay tolerates them. A kill
            // past the deadline the oracle has rerun already, so one here struck twice: a finding. Every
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
        if (differential::agreesWithOracle(*answer, outcome)
            || isWaitTrapOrderDivergence(program, expected, *answer))
            return {};
        return std::unexpected { differential::Divergence { .participant = "wasmtime",
                                                            .field = "agent 0 outcome",
                                                            .expected = differential::describe(outcome),
                                                            .actual = differential::describe(*answer) } };
    }

    /// The hang a guard of @p guard made of @p participant's run @p observed, if it ended the run
    /// (RunVerdict::Hung): nothing of such a run is compared, as where the guard cut the agents off is the
    /// machine's to decide.
    [[nodiscard]] std::optional<differential::Divergence> hangOf(
        differential::ThreadsObservation const& observed,
        std::string_view participant,
        differential::ThreadsGuard const& guard)
    {
        auto const& row = differential::RunFailureRows[std::to_underlying(observed.failure)];
        if (row.verdict != differential::RunVerdict::Hung)
            return std::nullopt;
        auto const budget = guard.budget ? std::format("{} ({} when run again)",
                                                       *guard.budget,
                                                       *guard.budget * differential::OracleRerunDeadlineScale)
                                         : std::string { "none" };
        return differential::Divergence {
            .participant = std::string { participant },
            .field = "failure",
            .expected =
                std::format("an end within its CPU-time budget of {} and its wall-clock deadline of {}",
                            budget,
                            guard.deadline),
            .actual = std::format("a hang: {}", row.name),
        };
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
    differential::ThreadsGuard const& guard,
    ThreadsTally* tally)
{
    auto const threadsProgram = differential::ThreadsProgram { .text = program.text,
                                                               .bytes = program.bytes,
                                                               .agents = program.agents };
    auto const config = differential::ThreadsRunConfig {
        .execution = row.execution, .mode = row.mode, .seed = seed, .guard = guard
    };
    auto rerunConfig = config;
    if (rerunConfig.guard.budget)
        *rerunConfig.guard.budget *= differential::OracleRerunDeadlineScale;
    // A run whose ending may be the machine's (RunFailureRows' recovery) runs once more, and that run is the
    // participant's answer: the same for every participant, the reference too.
    auto const observe = [&](differential::ThreadsParticipant const& participant) {
        auto observed = differential::observeThreads(participant, threadsProgram, config);
        if (differential::RunFailureRows[std::to_underlying(observed.failure)].recovery
            != differential::OracleRecovery::Rerun)
            return observed;
        if (tally != nullptr)
            tally->reruns.fetch_add(1, std::memory_order_relaxed);
        return differential::observeThreads(participant, threadsProgram, rerunConfig);
    };
    auto const mask = row.fields();
    auto const expected = observe(participants.front());
    if (expected.failure == differential::RunFailure::Harness)
        return std::unexpected { differential::Divergence { .participant =
                                                                std::string { participants.front().name },
                                                            .field = "harness",
                                                            .expected = "a run",
                                                            .actual = program.text } };
    if (auto hang = hangOf(expected, participants.front().name, guard))
        return std::unexpected { std::move(*hang) };
    for (auto const& participant: participants.subspan(1))
    {
        auto const actual = observe(participant);
        if (auto hang = hangOf(actual, participant.name, guard))
            return std::unexpected { std::move(*hang) };
        if (auto divergence = differential::compareThreads(expected, actual, mask, participant.name))
            return std::unexpected { std::move(*divergence) };
    }
    if (row.lane == ThreadsLane::T2s && oracles.singleAgent != nullptr)
        return compareWithWasmtime(*oracles.singleAgent, program, expected.agents.front());
    if (row.lane == ThreadsLane::T2 && oracles.agents != nullptr)
    {
        auto const answer = oracles.agents->run(threadsProgram, seed);
        if (!answer)
        {
            // Its own deadline is tolerated as T2s tolerates Wasmtime's timeout. A kill past it the client
            // has rerun already, so one here struck twice: a finding.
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

std::expected<std::vector<ThreadsLaneRow const*>, std::string> selectThreadsLanes(
    std::span<std::string_view const> rowFlags, std::optional<std::string_view> environment)
{
    constexpr auto Flag = FuzzRowFlags[std::to_underlying(FuzzRowFlag::Lane)].spelling;
    auto fromFlag = std::optional<std::string_view> {};
    for (auto const argument: rowFlags)
    {
        auto const equals = argument.find('=');
        if (equals == std::string_view::npos || argument.substr(0, equals) != Flag)
            return std::unexpected { std::format(
                "'{}' is no row flag of the threads target; it takes {}=<lane>", argument, Flag) };
        if (fromFlag)
            return std::unexpected { std::format("{} is given twice", Flag) };
        fromFlag = argument.substr(equals + 1);
    }
    auto const fromEnvironment = environment.value_or(std::string_view {});
    if (fromFlag && !fromEnvironment.empty() && *fromFlag != fromEnvironment)
        return std::unexpected { std::format(
            "{} and ISOLINE_FUZZ_LANE name different lanes; give one, or the same in both", Flag) };
    auto lanes = std::vector<ThreadsLaneRow const*> {};
    if (!fromFlag && fromEnvironment.empty())
    {
        for (auto const& row: ThreadsLanes)
            lanes.push_back(&row);
        return lanes;
    }
    auto const name = fromFlag.value_or(fromEnvironment);
    auto const lane = threadsLaneNamed(name);
    if (!lane)
        return std::unexpected { std::format("{} names no threads lane: '{}'; it takes t1, t2 or t2s",
                                             fromFlag ? Flag : std::string_view { "ISOLINE_FUZZ_LANE" },
                                             name) };
    lanes.push_back(&ThreadsLanes[std::to_underlying(*lane)]);
    return lanes;
}

std::expected<void, differential::Divergence> runThreadsLane(DifferentialInput const& input,
                                                             ThreadsLaneRow const& row,
                                                             ThreadsOracles const& oracles,
                                                             differential::ThreadsGuard const& guard,
                                                             ThreadsTally* tally)
{
    auto const program = generateThreadsModule(input.moduleEntropy, threadsShapeFor(row, input.seed));
    auto const participants = differential::threadsParticipants();
    return runThreadsProgram(row, program, input.seed, participants, oracles, guard, tally);
}

} // namespace isoline::fuzz
