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

#include "ProcessRunner.hpp"
#include "ThreadsObservation.hpp"
#include "ThreadsRunner.hpp"
#include "WasmtimeOracle.hpp"
#include <isoline/runtime/Trap.hpp>

// Wasmtime as lane T2's other side (P21 D14): its C API runs a threads program's agents, a wasmtime_store_t
// each on a thread of its own importing one wasmtime_sharedmemory_t, in the wasmtime-threads-runner process,
// so that no Isoline test binary links Wasmtime.
namespace isoline::differential
{

/// The environment variable naming the runner, where the build has one: it is built only in Release
/// configurations without a sanitizer, so most builds do not.
inline constexpr auto WasmtimeThreadsRunnerVariable = std::string_view { "ISOLINE_WASMTIME_THREADS_RUNNER" };

/// What lane T2 compares Wasmtime on: what a run of real threads cannot change, less the steps, which are
/// Isoline's own (Wasmtime has none) and are schedule-dependent anyway.
[[nodiscard]] FieldMask wasmtimeThreadsFields() noexcept;

/// What the runner answered: an observation whose every trap is the first code its message maps to, and the
/// codes that agree with each agent's trap (TrapMapping.hpp), which a message mapping to several keeps.
struct ThreadsRunnerAnswer
{
    ThreadsObservation observation;                                ///< Its steps zero.
    std::vector<std::span<runtime::TrapCode const>> agreeingTraps; ///< By agent; empty for one that returned.
    /// The wall clock from releasing the first agent to the last one's return, where the runner gave it.
    std::optional<std::chrono::nanoseconds> wallClock;

    /// The observation, each agent's trap replaced by @p expected's where that is one of the codes that
    /// agree with it, as agreesWithOracle() accepts any of them.
    /// @param expected The observation it is compared with.
    /// @return The observation to compare.
    [[nodiscard]] ThreadsObservation reconciledWith(ThreadsObservation const& expected) const;
};

/// Why the runner has no answer.
enum class ThreadsRunnerErrorKind : uint8_t
{
    ModuleFile, ///< The module's file could not be written.
    Process,    ///< The runner could not be run: it did not start, or it crashed.
    /// The process runner killed it, on the run's rerun too (OracleRecovery::Rerun): it used its deadline and
    /// the grace of CPU time, or reached the runner's wall-clock backstop (KillPolicy). A hang its own
    /// deadline cannot end, as a stall of the machine seldom strikes twice.
    Overran,
    Deadline, ///< Its own deadline interrupted the agents (ThreadsRunnerDeadlineExit): no answer to compare.
    Failed,   ///< It exited with another status: the module or a call failed outside a trap.
    Unparsed, ///< It answered, but not in the protocol.
};

/// The last ThreadsRunnerErrorKind, for checking ThreadsRunnerErrorRows' size.
inline constexpr auto LastThreadsRunnerErrorKind = ThreadsRunnerErrorKind::Unparsed;

/// One ThreadsRunnerErrorKind: its name, whose fault it is, and what the client does about it.
struct ThreadsRunnerErrorRow
{
    ThreadsRunnerErrorKind kind; ///< The kind.
    std::string_view name;       ///< Its name.
    OracleFault fault;           ///< Tolerated: the program is not compared; a harness fault: a finding.
    OracleRecovery recovery;     ///< What the client does about it before answering, as the oracle does.
};

/// Every ThreadsRunnerErrorKind, in order. Wasmtime's own deadline is tolerated as the single-agent oracle's
/// timeout is (OracleErrorKind::Exhausted); a kill past it is rerun as the oracle's is
/// (OracleErrorKind::Overran).
inline constexpr auto ThreadsRunnerErrorRows = std::to_array<ThreadsRunnerErrorRow>({
    { .kind = ThreadsRunnerErrorKind::ModuleFile,
      .name = "module file",
      .fault = OracleFault::HarnessFault,
      .recovery = OracleRecovery::Report },
    { .kind = ThreadsRunnerErrorKind::Process,
      .name = "process",
      .fault = OracleFault::HarnessFault,
      .recovery = OracleRecovery::Report },
    { .kind = ThreadsRunnerErrorKind::Overran,
      .name = "overran",
      .fault = OracleFault::HarnessFault,
      .recovery = OracleRecovery::Rerun },
    { .kind = ThreadsRunnerErrorKind::Deadline,
      .name = "deadline",
      .fault = OracleFault::Tolerated,
      .recovery = OracleRecovery::Report },
    { .kind = ThreadsRunnerErrorKind::Failed,
      .name = "failed",
      .fault = OracleFault::HarnessFault,
      .recovery = OracleRecovery::Report },
    { .kind = ThreadsRunnerErrorKind::Unparsed,
      .name = "unparsed",
      .fault = OracleFault::HarnessFault,
      .recovery = OracleRecovery::Report },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: ThreadsRunnerErrorRows)
            if (static_cast<std::size_t>(row.kind) != index++)
                return false;
        return index == std::to_underlying(LastThreadsRunnerErrorKind) + 1;
    }(),
    "ThreadsRunnerErrorRows holds one row per ThreadsRunnerErrorKind, at the index of its enumerator");

/// Why the runner has no answer, and what it saw.
struct ThreadsRunnerError
{
    ThreadsRunnerErrorKind kind = ThreadsRunnerErrorKind::Process; ///< Why.
    std::string detail;                                            ///< What it saw.

    /// Whose fault it is (ThreadsRunnerErrorRows).
    /// @return The fault.
    [[nodiscard]] OracleFault fault() const noexcept
    {
        return ThreadsRunnerErrorRows[std::to_underlying(kind)].fault;
    }
};

/// The status the runner exits with when its own deadline interrupted the agents.
inline constexpr auto ThreadsRunnerDeadlineExit = 3;

/// Parses the runner's standard output (the protocol of WasmtimeThreadsRunner) into an answer of @p agents
/// agents.
/// @param output The runner's standard output.
/// @param agents How many agents the program has.
/// @return The answer; or what does not parse.
[[nodiscard]] std::expected<ThreadsRunnerAnswer, std::string> parseThreadsRunnerOutput(
    std::string_view output, uint32_t agents);

/// Runs a threads program through the runner process. The line protocol, one run per process:
///
///   wasmtime-threads-runner <module> <agents> <seed> <deadline-ms>
///
/// runs export ThreadsAgentExport of the module once per agent, each with its index, on threads of its own,
/// against one shared memory of one page and ThreadsMaximumPages at most, imported as
/// ThreadsMemoryModule.ThreadsMemoryName (or the module's own, exported as ThreadsMemoryName). It prints, by
/// agent index, `agent <index> ok <r0> <r1> <r2> <r3> <r4>` (the AgentResult digests, in decimal) or
/// `agent <index> trap <Wasmtime's message>`, then `memory <pages> <FNV-1a 64 of every byte, in decimal>`,
/// optionally `time <nanoseconds>` (the agents' wall clock, which benchmark.py reads), and exits 0. Past the
/// deadline it interrupts every agent and exits with ThreadsRunnerDeadlineExit; any other exit is the
/// runner's failure. The seed is the run's, for a runner that varies its start order by it.
class WasmtimeThreadsRunner
{
  public:
    /// How long the agents of one run may take, by default.
    static constexpr auto DefaultDeadline = std::chrono::seconds { 60 };
    /// How much more than its deadline the process may use before it is killed, by default: its start, and
    /// Cranelift's compile of the module, which the deadline does not count. With the deadline, a CPU budget
    /// (ProcessRunner's KillRule); the wall time is bounded by the process runner's KillPolicy.
    static constexpr auto DefaultGrace = std::chrono::seconds { 10 };

    /// A client of @p runner, started through @p processes on files @p files writes.
    /// @param runner The wasmtime-threads-runner executable (or a stand-in that speaks its protocol).
    /// @param processes Runs it; must outlive the client.
    /// @param files Writes the modules it reads; must outlive the client.
    /// @param deadline How long the agents of one run may take; the runner interrupts them past it.
    /// @param grace How much more than @p deadline the process may use, of CPU time, before it is killed;
    ///              the wall time it may take is @p processes' to bound.
    WasmtimeThreadsRunner(std::filesystem::path runner,
                          IProcessRunner& processes,
                          IModuleFiles& files,
                          std::chrono::milliseconds deadline = DefaultDeadline,
                          std::chrono::milliseconds grace = DefaultGrace);

    /// Runs @p program, the seed @p seed, and once more where the first run's error asks for it
    /// (ThreadsRunnerErrorRow::recovery).
    /// @param program The program.
    /// @param seed The run's seed.
    /// @return What the runner answered; or why it has no answer.
    [[nodiscard]] std::expected<ThreadsRunnerAnswer, ThreadsRunnerError> run(ThreadsProgram const& program,
                                                                             uint64_t seed) const;

    /// How many runs were run a second time (OracleRecovery::Rerun): how noisy the machine is.
    /// @return The count, over the client's life.
    [[nodiscard]] uint64_t reruns() const noexcept { return _reruns.load(std::memory_order_relaxed); }

  private:
    /// One run of @p program, its process killed past @p killDeadline.
    [[nodiscard]] std::expected<ThreadsRunnerAnswer, ThreadsRunnerError> attempt(
        ThreadsProgram const& program, uint64_t seed, std::chrono::milliseconds killDeadline) const;

    std::filesystem::path _runner;
    IProcessRunner* _processes;
    IModuleFiles* _files;
    std::chrono::milliseconds _deadline;
    std::chrono::milliseconds _grace;
    /// The runs rerun: a statistic, so the const run() counts it.
    mutable std::atomic<uint64_t> _reruns { 0 };
};

} // namespace isoline::differential
