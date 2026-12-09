// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Clock.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace isoline::differential
{

/// How a process ended, and what it wrote.
struct ProcessResult
{
    int exitCode = 0;           ///< The status it exited with.
    std::string standardOutput; ///< Everything it wrote to standard output.
    std::string standardError;  ///< Everything it wrote to standard error.
};

/// Why a process gave no result.
enum class ProcessErrorKind : uint8_t
{
    NotStarted, ///< It could not be started: no such program, not executable, no file for its output.
    TimedOut, ///< It used its CPU budget, or was blocked past its wall-clock backstop: the runner killed it.
    Killed,   ///< It ended abnormally: a signal (POSIX), an NTSTATUS error status (Windows).
    Output,   ///< It ended, but its output could not be read back.
};

/// Why a process gave no result, and what the system said.
struct ProcessError
{
    ProcessErrorKind kind = ProcessErrorKind::NotStarted; ///< Why.
    std::string detail;                                   ///< The program, and the system's words.
};

/// A process the runner started, as the system names it: its process id on POSIX, its process handle on
/// Windows.
struct ChildProcess
{
    std::intptr_t native = 0; ///< The pid, or the HANDLE's bits.
};

/// What a process has used of the CPU: the seam the runner reads a child's budget through, so that tests
/// stand in for the system's accounting.
class IChildCpuClock
{
  public:
    virtual ~IChildCpuClock() = default;

    /// @param child A process that has not been waited for: running, or ended and not yet reaped.
    /// @return The CPU time, user and system, of every thread of @p child so far; nullopt where the system
    /// does
    ///         not tell.
    [[nodiscard]] virtual std::optional<std::chrono::nanoseconds> cpuTimeOf(
        ChildProcess child) const noexcept = 0;
};

/// The system's accounting of a process's CPU time: /proc on Linux, proc_pid_rusage() on macOS, the
/// kern.proc sysctl on FreeBSD, GetProcessTimes() on Windows; nullopt from every other system.
/// @return The clock, which lives as long as the process.
[[nodiscard]] IChildCpuClock const& systemChildCpuClock() noexcept;

/// @return This process, as systemChildCpuClock() reads a child: what its test reads its own CPU time by.
[[nodiscard]] ChildProcess thisProcess() noexcept;

/// What the runner does with a child that is still running, after each look at its clocks.
enum class KillVerdict : uint8_t
{
    KeepRunning,        ///< Within its CPU budget and its wall-clock backstop.
    CpuBudgetSpent,     ///< It used its CPU budget: hung while running, it is killed.
    WallBackstopPassed, ///< Within its CPU budget, but past the backstop: blocked rather than starved.
    DeadlinePassed, ///< Its CPU time is unknown here, and its wall time reached the budget: the rule before.
};

/// One row of KillTable.
struct KillRow
{
    KillVerdict verdict;     ///< The verdict; equal to the row's index.
    std::string_view reason; ///< What a ProcessError of a child it ended says; empty where it ends none.
};

/// Every KillVerdict's row, in enumerator order.
inline constexpr auto KillTable = std::to_array<KillRow>({
    { .verdict = KillVerdict::KeepRunning, .reason = "" },
    { .verdict = KillVerdict::CpuBudgetSpent, .reason = "used up its CPU time" },
    { .verdict = KillVerdict::WallBackstopPassed, .reason = "was blocked past its wall-clock backstop" },
    { .verdict = KillVerdict::DeadlinePassed, .reason = "ran past its deadline" },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: KillTable)
            if (static_cast<std::size_t>(row.verdict) != index++)
                return false;
        return true;
    }(),
    "KillTable must hold one row per KillVerdict, at the index of its enumerator");

/// How many CPU budgets of wall time a child may take while it uses less than its budget of CPU: room for a
/// starved child to finish, a bound on a blocked one.
inline constexpr auto WallBackstopFactor = 10;

/// When the runner ends a child (isoline#113): on its own CPU time, as the threads fuzzer's in-process guard
/// does, so that a child starved of the CPU is not mistaken for a hung one; and on wall time only past a
/// backstop, for a child that is blocked and uses no CPU at all.
struct KillRule
{
    std::chrono::nanoseconds cpuBudget;    ///< The CPU time it may use: the run's timeout.
    std::chrono::nanoseconds wallBackstop; ///< The wall time it may take regardless.
};

/// @param timeout A run's timeout.
/// @return The rule a run of @p timeout ends its child by.
[[nodiscard]] constexpr KillRule killRuleFor(std::chrono::milliseconds timeout) noexcept
{
    return KillRule { .cpuBudget = timeout, .wallBackstop = timeout * WallBackstopFactor };
}

/// Judges a running child.
/// @param rule The run's rule.
/// @param cpuUsed The child's CPU time so far, or nullopt where the system does not report it.
/// @param wallElapsed The wall time since it started.
/// @return What to do with it.
[[nodiscard]] constexpr KillVerdict judge(KillRule const& rule,
                                          std::optional<std::chrono::nanoseconds> cpuUsed,
                                          std::chrono::nanoseconds wallElapsed) noexcept
{
    if (!cpuUsed)
        return wallElapsed >= rule.cpuBudget ? KillVerdict::DeadlinePassed : KillVerdict::KeepRunning;
    if (*cpuUsed >= rule.cpuBudget)
        return KillVerdict::CpuBudgetSpent;
    if (wallElapsed >= rule.wallBackstop)
        return KillVerdict::WallBackstopPassed;
    return KillVerdict::KeepRunning;
}

/// @param verdict A verdict that ends a child.
/// @return What its ProcessError says of the child.
[[nodiscard]] constexpr std::string_view killReasonOf(KillVerdict verdict) noexcept
{
    return KillTable.at(static_cast<std::size_t>(verdict)).reason;
}

/// The clocks a runner judges its children by.
struct ProcessClocks
{
    IChildCpuClock const& cpu; ///< A child's CPU time; outlives the runner.
    core::IClock const& wall;  ///< The wall time since a child started; outlives the runner.
};

/// Runs a program to its end: the seam the Wasmtime oracle runs Wasmtime through, so that its tests replay
/// recorded outputs instead.
class IProcessRunner
{
  public:
    virtual ~IProcessRunner() = default;

    /// Runs @p program with @p arguments, its standard input empty, and waits for it to end. A program that
    /// uses @p timeout of CPU time is killed, and so is one that takes WallBackstopFactor times @p timeout of
    /// wall time (killRuleFor()): a program starved of the CPU is not killed for the wall time it waits.
    /// @param program The executable.
    /// @param arguments Its arguments, each passed as it is (no shell reads them).
    /// @param timeout The CPU time it may use.
    /// @return How it ended, or why it gave no result.
    [[nodiscard]] virtual std::expected<ProcessResult, ProcessError> run(
        std::filesystem::path const& program,
        std::span<std::string const> arguments,
        std::chrono::milliseconds timeout) = 0;
};

/// The operating system's processes: fork and execv, or CreateProcessW on Windows (one source file per
/// platform, chosen by CMake). Each output goes to a file of its own in the scratch directory, read back and
/// removed when the process ends, so that neither pipe can fill and block it. A child is judged by its clocks
/// (KillRule) every few milliseconds while it runs.
class ProcessRunner final: public IProcessRunner
{
  public:
    /// A runner keeping the outputs of the processes it runs in @p scratchDirectory while they run, judging
    /// them by the system's clocks: systemChildCpuClock() and core::defaultSteadyClock().
    /// @param scratchDirectory An existing directory the runner may create and remove files in.
    explicit ProcessRunner(std::filesystem::path scratchDirectory);

    /// A runner as above, judging the processes it runs by @p clocks.
    /// @param scratchDirectory An existing directory the runner may create and remove files in.
    /// @param clocks A child's CPU time and the wall time; both outlive the runner.
    ProcessRunner(std::filesystem::path scratchDirectory, ProcessClocks clocks);

    /// @copydoc IProcessRunner::run
    [[nodiscard]] std::expected<ProcessResult, ProcessError> run(std::filesystem::path const& program,
                                                                 std::span<std::string const> arguments,
                                                                 std::chrono::milliseconds timeout) override;

  private:
    std::filesystem::path _scratchDirectory;
    IChildCpuClock const* _cpuClock; ///< A child's CPU time.
    core::IClock const* _wallClock;  ///< The wall time since a child started.
    uint64_t _runs = 0;              ///< The processes run so far, which names each one's output files.
};

/// What a platform's ProcessRunner::run() does once its process ended: reads both outputs back, and removes
/// their files.
/// @param outputPath Standard output's file.
/// @param errorPath Standard error's file.
/// @param exitCode The status the process exited with.
/// @return The result, or ProcessErrorKind::Output.
[[nodiscard]] std::expected<ProcessResult, ProcessError> readOutputs(std::filesystem::path const& outputPath,
                                                                     std::filesystem::path const& errorPath,
                                                                     int exitCode);

/// Removes both output files, as far as they exist.
/// @param outputPath Standard output's file.
/// @param errorPath Standard error's file.
void removeOutputs(std::filesystem::path const& outputPath, std::filesystem::path const& errorPath) noexcept;

} // namespace isoline::differential
