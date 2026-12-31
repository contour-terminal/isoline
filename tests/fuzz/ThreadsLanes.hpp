// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "FuzzTargets.hpp"
#include "ThreadsGenerator.hpp"
#include <Observation.hpp>
#include <ProcessRunner.hpp>
#include <ThreadsObservation.hpp>
#include <ThreadsRunner.hpp>
#include <WasmtimeOracle.hpp>
#include <WasmtimeThreadsRunner.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

// The threads lanes (P21 D10) as the threads fuzz target and its tests run them: a program generated from
// an input, run on every engine of the build, each observation compared with the reference's in the lane's
// fields.
namespace isoline::fuzz
{

/// A threads lane.
enum class ThreadsLane : uint8_t
{
    T1,  ///< Exact, under the interleaving scheduler.
    T2,  ///< Race-free programs on real threads: the schedule-independent fields.
    T2s, ///< One agent on real threads, the unrestricted generator: exact.
};

/// The last ThreadsLane enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastThreadsLane = ThreadsLane::T2s;

/// The shapes T1's programs come in, one picked per input by its seed.
inline constexpr auto T1Shapes = std::to_array<ThreadsShape>(
    { ThreadsShape::Interleaved, ThreadsShape::GrowWhileParked, ThreadsShape::RaceFree });
/// T2's: race-free alone.
inline constexpr auto T2Shapes = std::to_array<ThreadsShape>({ ThreadsShape::RaceFree });
/// T2s's: one agent.
inline constexpr auto T2sShapes = std::to_array<ThreadsShape>({ ThreadsShape::SingleAgent });

/// One threads lane: its name, its programs, how they run, and what is compared.
struct ThreadsLaneRow
{
    ThreadsLane lane;                             ///< The lane, at its enumerator's index.
    std::string_view name;                        ///< Its name, as ISOLINE_FUZZ_LANE spells it.
    std::span<ThreadsShape const> shapes;         ///< The shapes its programs come in.
    differential::ThreadsExecution execution;     ///< How their agents take turns.
    runtime::ExecutionMode mode;                  ///< What the code is lowered for.
    differential::FieldMask (*fields)() noexcept; ///< What is compared.
    std::string_view reason;                      ///< Why it exists.
};

/// Every threads lane, in ThreadsLane order.
inline constexpr auto ThreadsLanes = std::to_array<ThreadsLaneRow>({
    { .lane = ThreadsLane::T1,
      .name = "t1",
      .shapes = T1Shapes,
      .execution = differential::ThreadsExecution::Interleaved,
      .mode = runtime::ExecutionMode::Deterministic,
      .fields = &differential::everyThreadsField,
      .reason = "T1: one schedule of a seed on every engine; every value, the schedule-dependent ones too" },
    { .lane = ThreadsLane::T2,
      .name = "t2",
      .shapes = T2Shapes,
      .execution = differential::ThreadsExecution::RealThreads,
      .mode = runtime::ExecutionMode::Production,
      .fields = &differential::scheduleIndependentFields,
      .reason = "T2: production code on real threads; what no schedule changes" },
    { .lane = ThreadsLane::T2s,
      .name = "t2s",
      .shapes = T2sShapes,
      .execution = differential::ThreadsExecution::RealThreads,
      .mode = runtime::ExecutionMode::Production,
      .fields = &differential::everyThreadsField,
      .reason = "T2s: production code, no observer, one agent: everything, exactly" },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: ThreadsLanes)
            if (static_cast<std::size_t>(row.lane) != index++)
                return false;
        return index == std::to_underlying(LastThreadsLane) + 1;
    }(),
    "ThreadsLanes holds one row per ThreadsLane, at the index of its enumerator");

/// The lane named @p name.
/// @param name A lane's name.
/// @return The lane; none for a name no row has.
[[nodiscard]] std::optional<ThreadsLane> threadsLaneNamed(std::string_view name) noexcept;

/// The lanes a run of the threads target runs: the one a fuzz-table row's `-isoline_lane=` names (the only
/// row flag the target reads), or ISOLINE_FUZZ_LANE, and every lane when neither names one. A flag, unlike
/// the environment, reaches the target through every runner that passes libFuzzer's flags on (OSS-Fuzz's).
/// @param rowFlags The command line's row flags (splitRowFlags()).
/// @param environment ISOLINE_FUZZ_LANE's value; none, or empty, names no lane.
/// @return The lanes' ThreadsLanes rows, at least one, or why the selection is refused: another flag, a flag
///         given twice, an unknown name, or a flag and an environment that name different lanes.
[[nodiscard]] std::expected<std::vector<ThreadsLaneRow const*>, std::string> selectThreadsLanes(
    std::span<std::string_view const> rowFlags, std::optional<std::string_view> environment);

/// The shape of the input of @p seed in @p row's lane: one of its shapes, by the seed's high half.
/// @param row The lane.
/// @param seed The input's seed.
/// @return The shape.
[[nodiscard]] ThreadsShape threadsShapeFor(ThreadsLaneRow const& row, uint64_t seed) noexcept;

/// How long Wasmtime may take for one input, by its own timeout (T2s) or the threads runner's deadline (T2).
inline constexpr auto ThreadsWasmtimeTimeout = std::chrono::seconds { 2 };
/// How much more than ThreadsWasmtimeTimeout a Wasmtime process may use before it is killed: its start and
/// Cranelift's compile. With the timeout, the CPU budget the process runner judges it by (KillRule); without
/// it a slow start became a hard divergence.
inline constexpr auto ThreadsWasmtimeGrace = std::chrono::seconds { 3 };
/// The wall time a Wasmtime process of the threads lanes may take whatever CPU time it used: a process
/// blocked where no CPU time passes (an agent parked in memory.atomic.wait32 with no timeout, which no epoch
/// interrupts) is killed here, and then its one rerun (OracleRecovery::Rerun) too, which the same runner
/// bounds alike. Room for a starved process: 2.4 times its CPU budget of wall time.
inline constexpr auto ThreadsWasmtimeBackstop = std::chrono::seconds { 12 };
/// The kill policy of the process runner the threads lanes run Wasmtime through.
inline constexpr auto ThreadsWasmtimeKillPolicy =
    differential::KillPolicy { .maxWallBackstop = ThreadsWasmtimeBackstop };

/// The process runner the threads fuzzer runs Wasmtime through, holding ThreadsWasmtimeKillPolicy. The fuzzer
/// and its test both build it here, so the test fails if the fuzzer's runner stops carrying the policy.
/// @param scratch An existing directory the runner may create and remove files in.
/// @return The runner.
[[nodiscard]] inline differential::ProcessRunner makeThreadsWasmtimeRunner(std::filesystem::path scratch)
{
    return differential::ProcessRunner { std::move(scratch), ThreadsWasmtimeKillPolicy };
}

/// Wasmtime, where a run has it: its command line for one agent (T2s), its runner process for several (T2).
struct ThreadsOracles
{
    differential::WasmtimeOracle const* singleAgent = nullptr;   ///< T2s's; none without Wasmtime.
    differential::WasmtimeThreadsRunner const* agents = nullptr; ///< T2's; none without the runner.
};

/// What the lanes count of the runs they make, for a fuzzer's final statistics.
struct ThreadsTally
{
    /// The engines' runs run a second time (RunFailureRows' OracleRecovery::Rerun): how noisy the machine is.
    std::atomic<uint64_t> reruns {};
};

/// Runs @p program on @p participants in @p row's lane, the first one the expected side, and against the
/// oracles @p oracles has for the lane.
/// @param row The lane.
/// @param program The program.
/// @param seed The run's seed: the scheduler's under T1.
/// @param participants The engines, the reference first.
/// @param oracles Wasmtime, where the run has it.
/// @param guard What ends each engine's run that does not end by itself. A run past its budget runs once more
///              with more (RunFailureRows' recovery); a run it ends for good is a hang of that engine, the
///              reference's too, and nothing of it is compared (RunVerdict::Hung).
/// @param tally What the runs count; none, nothing is counted.
/// @return Nothing, or the first divergence.
[[nodiscard]] std::expected<void, differential::Divergence> runThreadsProgram(
    ThreadsLaneRow const& row,
    ThreadsModule const& program,
    uint64_t seed,
    std::span<differential::ThreadsParticipant const> participants,
    ThreadsOracles const& oracles = {},
    differential::ThreadsGuard const& guard = {},
    ThreadsTally* tally = nullptr);

/// Generates the program of @p input in @p row's lane (threadsShapeFor()) and runs it on every engine of
/// the build (runThreadsProgram()).
/// @param input The input, split as the differential target splits it.
/// @param row The lane.
/// @param oracles Wasmtime, where the run has it.
/// @param guard What ends each engine's run that does not end by itself (runThreadsProgram()).
/// @param tally What the runs count; none, nothing is counted.
/// @return Nothing, or the first divergence.
[[nodiscard]] std::expected<void, differential::Divergence> runThreadsLane(
    DifferentialInput const& input,
    ThreadsLaneRow const& row,
    ThreadsOracles const& oracles = {},
    differential::ThreadsGuard const& guard = {},
    ThreadsTally* tally = nullptr);

} // namespace isoline::fuzz
