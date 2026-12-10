// SPDX-License-Identifier: Apache-2.0
// isoline_threads_fuzzer: generates a threads program from each input (ThreadsGenerator.hpp) and runs it on
// every engine of the build in every threads lane (ThreadsLanes.hpp), or the one a non-empty
// ISOLINE_FUZZ_LANE names (t1, t2, t2s), and reports the first divergence as a finding. Where
// ISOLINE_WASMTIME names Wasmtime, T2s compares it too; where ISOLINE_WASMTIME_THREADS_RUNNER names
// wasmtime-threads-runner, T2. Every engine's run has EngineGuard, and Wasmtime's ThreadsWasmtimeTimeout and
// ThreadsWasmtimeBackstop: a hang is a divergence naming the engine that hung, not libFuzzer's anonymous
// timeout.
#include <core/Environment.hpp>

#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "FuzzTargets.hpp"
#include "FuzzTools.hpp"
#include "FuzzerEntry.hpp"
#include "ThreadsLanes.hpp"
#include <ProcessRunner.hpp>
#include <WasmtimeOracle.hpp>
#include <WasmtimeThreadsRunner.hpp>

namespace
{

/// What ends one engine's run of an input that does not end by itself, so that the divergence names the
/// engine that hung. Its budget is the CPU time of the run's agents' threads: the inputs' runs spend
/// milliseconds of it, and a machine that starves the process stretches them on the wall clock without
/// spending more, which a deadline of 2 s on the wall clock, as it was, mistook for a hang and then compared
/// where it cut the agents off (P21b's campaign: a run of a few milliseconds took up to 19 s under
/// SCHED_IDLE). A run past it runs once more with four times it (RunFailureRows), as a loaded machine charged
/// runs of a few milliseconds 2 s of it. The wall-clock deadline guards only a run blocked where no CPU time
/// passes, and is given what room the -timeout every documented command line gives libFuzzer
/// (DocumentedLibFuzzerTimeout) leaves.
constexpr auto EngineGuard = isoline::differential::ThreadsGuard { .budget = std::chrono::seconds { 2 },
                                                                   .deadline = std::chrono::seconds { 25 } };
// Wasmtime's processes (ThreadsLanes.hpp): ThreadsWasmtimeTimeout and ThreadsWasmtimeGrace are the CPU time
// one may use, ThreadsWasmtimeBackstop the wall time it may take, through ThreadsWasmtimeKillPolicy.

static_assert(
    *EngineGuard.budget * (1 + isoline::differential::OracleRerunDeadlineScale)
        < isoline::fuzz::fuzzToolRow(isoline::fuzz::FuzzTool::ThreadsFuzzer).libFuzzerTimeout,
    "an engine's run that spins, ended at its budget and again at its rerun's, must be ended before "
    "libFuzzer's -timeout names the input a timeout");
static_assert(EngineGuard.deadline
                  < isoline::fuzz::fuzzToolRow(isoline::fuzz::FuzzTool::ThreadsFuzzer).libFuzzerTimeout,
              "an engine's run blocked for good must be ended before libFuzzer's -timeout names the input a "
              "timeout");
static_assert(isoline::fuzz::ThreadsWasmtimeBackstop
                  >= isoline::fuzz::ThreadsWasmtimeTimeout + isoline::fuzz::ThreadsWasmtimeGrace,
              "the backstop must leave the first run's CPU budget room to act");
static_assert(isoline::fuzz::ThreadsWasmtimeBackstop
                      * 2 /* the run and its one rerun (OracleRecovery::Rerun) */
                  < isoline::fuzz::fuzzToolRow(isoline::fuzz::FuzzTool::ThreadsFuzzer).libFuzzerTimeout,
              "a blocked Wasmtime and its rerun must both be killed before libFuzzer's -timeout");

/// What every input runs with: set once, at initialization.
struct Configuration
{
    std::vector<isoline::fuzz::ThreadsLaneRow const*> lanes;
    std::optional<isoline::differential::ProcessRunner> processes;
    std::optional<isoline::differential::ReusedModuleFile>
        files; ///< One file per process, however long it runs.
    std::optional<isoline::differential::WasmtimeOracle> singleAgent;
    std::optional<isoline::differential::WasmtimeThreadsRunner> agents;
    isoline::fuzz::ThreadsTally tally; ///< What the lanes counted of the engines' runs.
};

auto configuration = Configuration {};

/// Prints how many Wasmtime calls and threads-runner runs were rerun after a kill past their deadline, and
/// how many engine runs after spending their CPU-time budget, beside libFuzzer's final statistics: a count
/// that climbs names a noisy machine.
void printReruns()
{
    if (configuration.singleAgent)
        std::println(stderr, "stat::wasmtime_oracle_reruns: {}", configuration.singleAgent->reruns());
    if (configuration.agents)
        std::println(stderr, "stat::wasmtime_threads_runner_reruns: {}", configuration.agents->reruns());
    std::println(stderr, "stat::threads_engine_reruns: {}", configuration.tally.reruns.load());
}

std::expected<void, std::string> initialize(std::span<std::string_view const> /*rowFlags*/)
{
    auto const environment = core::LiveEnvironment {};
    auto const name = environment.get("ISOLINE_FUZZ_LANE");
    for (auto const& row: isoline::fuzz::ThreadsLanes)
        if (!name || name->empty() || *name == row.name)
            configuration.lanes.push_back(&row);
    if (configuration.lanes.empty())
        return std::unexpected { std::format(
            "ISOLINE_FUZZ_LANE names no threads lane: '{}'; it takes t1, t2 or t2s", *name) };
    auto const wasmtime = environment.get("ISOLINE_WASMTIME");
    auto const runner = environment.get(isoline::differential::WasmtimeThreadsRunnerVariable);
    if ((wasmtime && !wasmtime->empty()) || (runner && !runner->empty()))
    {
        auto const scratch = std::filesystem::temp_directory_path() / "isoline-threads-fuzzer";
        std::filesystem::create_directories(scratch);
        configuration.processes.emplace(isoline::fuzz::makeThreadsWasmtimeRunner(scratch));
        configuration.files.emplace(scratch / "modules");
    }
    if (wasmtime && !wasmtime->empty())
        configuration.singleAgent.emplace(*wasmtime,
                                          *configuration.processes,
                                          *configuration.files,
                                          isoline::fuzz::ThreadsWasmtimeTimeout,
                                          isoline::fuzz::ThreadsWasmtimeGrace);
    if (runner && !runner->empty())
        configuration.agents.emplace(*runner,
                                     *configuration.processes,
                                     *configuration.files,
                                     isoline::fuzz::ThreadsWasmtimeTimeout,
                                     isoline::fuzz::ThreadsWasmtimeGrace);
    std::ignore = std::atexit(&printReruns);
    for (auto const* const row: configuration.lanes)
        std::println(stderr, "isoline_threads_fuzzer: lane {}: {}", row->name, row->reason);
    std::println(stderr,
                 "isoline_threads_fuzzer: Wasmtime: {} (T2s), {} (T2)",
                 configuration.singleAgent ? "compared" : "not compared, ISOLINE_WASMTIME is not set",
                 configuration.agents ? "compared"
                                      : "not compared, ISOLINE_WASMTIME_THREADS_RUNNER is not set");
    return {};
}

std::expected<void, std::string> run(std::span<std::byte const> input)
{
    auto const split = isoline::fuzz::splitDifferentialInput(input);
    auto const oracles = isoline::fuzz::ThreadsOracles {
        .singleAgent = configuration.singleAgent ? &*configuration.singleAgent : nullptr,
        .agents = configuration.agents ? &*configuration.agents : nullptr,
    };
    for (auto const* const row: configuration.lanes)
        if (auto const outcome =
                isoline::fuzz::runThreadsLane(split, *row, oracles, EngineGuard, &configuration.tally);
            !outcome)
            return std::unexpected { std::format("isoline_threads_fuzzer: DIVERGENCE in lane {}: {} differs "
                                                 "from the reference interpreter in {}\n"
                                                 "  reference interpreter: {}\n"
                                                 "  {}: {}\n",
                                                 row->name,
                                                 outcome.error().participant,
                                                 outcome.error().field,
                                                 outcome.error().expected,
                                                 outcome.error().participant,
                                                 outcome.error().actual) };
    return {};
}

} // namespace

isoline::fuzz::FuzzerEntry const isoline::fuzz::thisFuzzer {
    .tool = isoline::fuzz::FuzzTool::ThreadsFuzzer,
    .rowFlags = isoline::fuzz::RowFlagUse::Refused,
    .initialize = &initialize,
    .run = &run,
};
