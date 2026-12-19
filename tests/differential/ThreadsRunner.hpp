// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Clock.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ThreadsObservation.hpp"
#include <isoline/api/Types.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/ModuleCode.hpp>

// Runs a threads program (ThreadsObservation.hpp) on one engine: each agent a store of its own sharing one
// memory, either serialized by the interleaving scheduler (lane T1) or on real threads (T2, T2s).
namespace isoline::differential
{

/// One engine a threads lane compares.
struct ThreadsParticipant
{
    std::string_view name;           ///< Its name in a Divergence: "reference", "interpreter.switch".
    runtime::ExecutionEngine engine; ///< The engine.
    api::Dispatch dispatch;          ///< The interpreter's dispatch; the reference ignores it.
    /// The CPU features the compiled engine's code may use: the host's, or the host's without one whose
    /// lowering has a fallback (arm64's LL/SC loops for LSE). The interpreters ignore them.
    compiler::machine::CpuFeatures cpuFeatures {};
    /// The module's text as this participant runs it: null for every real engine, which runs the program's
    /// bytes; a test engine's injected divergence otherwise (Differential.injectedDivergenceIsFound).
    std::string (*rewrite)(std::string_view text) = nullptr;
};

/// The engines of the build that run threads: the reference, the interpreter under each of its dispatches,
/// and, where the host runs compiled code, the compiled engine under each of the host's CPU feature sets
/// (testing::CompiledFeatureRows): "compiled" with every feature the host has, and, on an arm64 host with
/// LSE, "compiled.llsc" without it, whose atomics are the LL/SC loops.
/// @return They, the reference first.
[[nodiscard]] std::vector<ThreadsParticipant> threadsParticipants();

/// How a run's agents take turns.
enum class ThreadsExecution : uint8_t
{
    /// Serialized by InterleavingScheduler of the run's seed, which is each store's poll observer and wait
    /// environment: the same seed, the same interleaving and the same virtual clock on every engine (T1).
    Interleaved,
    /// Each on a thread of its own, at once, with no observer and the real clock: production code (T2, T2s).
    RealThreads,
};

/// A threads program: the module every agent instantiates, and how many agents run it.
struct ThreadsProgram
{
    std::string_view text;            ///< The module in the text format, for a participant that rewrites it.
    std::span<std::byte const> bytes; ///< The module.
    uint32_t agents = 1;              ///< How many agents run it.
};

/// How long a run may take on the wall clock unless its caller says otherwise; a fuzzer passes one below its
/// -timeout, so that a hang is RunFailure::Deadline, naming the engine, rather than libFuzzer's timeout.
inline constexpr auto DefaultThreadsDeadline = std::chrono::milliseconds { 30'000 };

/// What ends a run that does not end by itself, and so names the engine that hung rather than leaving it to
/// libFuzzer's anonymous -timeout. Neither guard's ending is ever compared (RunVerdict::Hung): where it cut
/// the agents off is the machine's to decide.
struct ThreadsGuard
{
    /// How much CPU time the run's agents may spend (RunFailure::Budget); none, no limit. It counts only the
    /// work of the threads the run started for its agents (ThreadsCpuClock), so neither a machine that
    /// starves the process, stretching the run on the wall clock, nor another thread of the process spends
    /// it: what guards a run that spins.
    std::optional<std::chrono::milliseconds> budget = std::nullopt;
    /// How long the run may take on the wall clock (RunFailure::Deadline): what guards a run blocked where no
    /// CPU time passes, an agent waiting forever for a wake-up that was lost. A starved machine stretches
    /// every run on it, so a fuzzer gives it all the room its -timeout leaves.
    std::chrono::milliseconds deadline = DefaultThreadsDeadline;
    /// The clock the budget is measured on: the run's agents' CPU time (ThreadsCpuClock) where null; a test's
    /// own clock otherwise.
    core::IClock const* budgetClock = nullptr;
};

/// How one run goes.
struct ThreadsRunConfig
{
    ThreadsExecution execution = ThreadsExecution::Interleaved;          ///< How the agents take turns.
    runtime::ExecutionMode mode = runtime::ExecutionMode::Deterministic; ///< What the code is lowered for.
    uint64_t seed = 0;     ///< The scheduler's seed, under Interleaved.
    ThreadsGuard guard {}; ///< What ends it if it does not end by itself.
    runtime::ParkSpin parkSpin =
        runtime::DefaultParkSpin; ///< How long a wait spins first (EngineConfig::parkSpin).
};

/// Runs @p program on @p participant as @p config says: a shared memory of one page, ThreadsMaximumPages at
/// most, made by the host (or the program's own, exported, when it imports none); one store per agent, each
/// calling ThreadsAgentExport with its index; then the memory read back.
/// @param participant The engine.
/// @param program The program.
/// @param config How the run goes.
/// @return What it observed; a failure of the harness's own (RunFailure::Harness) when the module did not
///         load or an agent could not be set up.
[[nodiscard]] ThreadsObservation observeThreads(ThreadsParticipant const& participant,
                                                ThreadsProgram const& program,
                                                ThreadsRunConfig const& config);

} // namespace isoline::differential
