// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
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

    /// The observation, each agent's trap replaced by @p expected's where that is one of the codes that
    /// agree with it, as agreesWithOracle() accepts any of them.
    /// @param expected The observation it is compared with.
    /// @return The observation to compare.
    [[nodiscard]] ThreadsObservation reconciledWith(ThreadsObservation const& expected) const;
};

/// Parses the runner's standard output (the protocol of WasmtimeThreadsRunner) into an answer of @p agents
/// agents.
/// @param output The runner's standard output.
/// @param agents How many agents the program has.
/// @return The answer; or what does not parse.
[[nodiscard]] std::expected<ThreadsRunnerAnswer, std::string> parseThreadsRunnerOutput(
    std::string_view output, uint32_t agents);

/// Runs a threads program through the runner process. The line protocol, one run per process:
///
///   wasmtime-threads-runner <module> <agents> <seed>
///
/// runs export ThreadsAgentExport of the module once per agent, each with its index, on threads of its own,
/// against one shared memory of one page and ThreadsMaximumPages at most, imported as
/// ThreadsMemoryModule.ThreadsMemoryName (or the module's own, exported as ThreadsMemoryName). It prints, by
/// agent index, `agent <index> ok <r0> <r1> <r2> <r3> <r4>` (the AgentResult digests, in decimal) or
/// `agent <index> trap <Wasmtime's message>`, then `memory <pages> <FNV-1a 64 of every byte, in decimal>`,
/// and exits 0. Any other exit is the runner's failure. The seed is the run's, for a runner that varies its
/// start order by it.
class WasmtimeThreadsRunner
{
  public:
    /// How long one run may take.
    static constexpr auto DefaultTimeout = std::chrono::seconds { 60 };

    /// A client of @p runner, started through @p processes on files @p files writes.
    /// @param runner The wasmtime-threads-runner executable (or a stand-in that speaks its protocol).
    /// @param processes Runs it; must outlive the client.
    /// @param files Writes the modules it reads; must outlive the client.
    /// @param timeout How long it may take one run.
    WasmtimeThreadsRunner(std::filesystem::path runner,
                          IProcessRunner& processes,
                          IModuleFiles& files,
                          std::chrono::milliseconds timeout = DefaultTimeout);

    /// Runs @p program, the seed @p seed.
    /// @param program The program.
    /// @param seed The run's seed.
    /// @return What the runner answered; or why it has no answer.
    [[nodiscard]] std::expected<ThreadsRunnerAnswer, std::string> run(ThreadsProgram const& program,
                                                                      uint64_t seed) const;

  private:
    std::filesystem::path _runner;
    IProcessRunner* _processes;
    IModuleFiles* _files;
    std::chrono::milliseconds _timeout;
};

} // namespace isoline::differential
