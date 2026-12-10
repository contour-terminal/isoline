// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>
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
    TimedOut,   ///< It used its CPU budget, or reached its wall-clock backstop: the runner killed it.
    Killed,     ///< It ended abnormally: a signal (POSIX), an NTSTATUS error status (Windows).
    Output,     ///< It ended, but its output could not be read back.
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
    KeepRunning,    ///< Within its CPU budget (or within the budget's length of wall time), and its backstop.
    CpuBudgetSpent, ///< It used its CPU budget, and ran at least the budget's length of wall time.
    /// It reached its wall-clock backstop before the CPU rule ended it: blocked, or starved to less than
    /// cpuBudget / wallBackstop of a CPU (a tenth, by WallBackstopFactor alone). The runner cannot tell
    /// which.
    WallBackstopPassed,
    DeadlinePassed, ///< Its CPU time was never known, and its wall time reached the budget: the rule before.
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
    { .verdict = KillVerdict::WallBackstopPassed, .reason = "reached its wall-clock backstop" },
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
/// starved child to finish, a bound on a blocked one. A KillPolicy may bound it lower.
inline constexpr auto WallBackstopFactor = 10;

/// When the runner ends a child (isoline#113): on its own CPU time, as the threads fuzzer's in-process guard
/// does, so that a child starved of the CPU is not mistaken for a hung one; and on wall time only past a
/// backstop, for a child that is blocked and uses no CPU at all.
struct KillRule
{
    std::chrono::nanoseconds cpuBudget;    ///< The CPU time it may use: the run's timeout.
    std::chrono::nanoseconds wallBackstop; ///< The wall time it may take regardless.
};

/// The ceiling on every run's wall-clock backstop where a runner is given no other: twice the longest a
/// Wasmtime oracle's run took on its defaults before isoline#113 (its 10 s timeout and 50 s ProcessGrace,
/// killed at 60 s), where the factor alone would allow 600 s. A run and its one rerun (#107's
/// OracleRerunDeadlineScale) then take 240 s at most, well within a corpus shard's ctest TIMEOUT of 3600 s
/// (tests/differential/CMakeLists.txt). It bounds nothing shorter: a run of a 12 s timeout or less keeps
/// its full WallBackstopFactor, as the threads fuzzer's 5 s does (a 50 s backstop).
inline constexpr auto DefaultMaxWallBackstop = std::chrono::milliseconds { std::chrono::seconds { 120 } };

/// What a runner bounds every run's wall time by, whatever the run's timeout: given to its constructor. A
/// caller whose own watchdog runs on wall time (libFuzzer's -timeout) keeps a blocked child's backstop below
/// it here.
struct KillPolicy
{
    /// The longest wall-clock backstop a run gets: a run's is the lesser of this and WallBackstopFactor times
    /// its timeout.
    std::chrono::milliseconds maxWallBackstop = DefaultMaxWallBackstop;

    /// Equal when both bound the backstop alike.
    bool operator==(KillPolicy const&) const = default;
};

/// @param timeout A run's timeout.
/// @param policy The runner's bound on the backstop.
/// @pre @p policy's maxWallBackstop is positive: a backstop of nothing would kill every child at its first
///      look.
/// @return The rule a run of @p timeout ends its child by: a CPU budget of @p timeout, and a backstop of
///         WallBackstopFactor times @p timeout or the policy's maxWallBackstop, whichever is less.
[[nodiscard]] constexpr KillRule killRuleFor(std::chrono::milliseconds timeout,
                                             KillPolicy const& policy) noexcept
{
    Require(policy.maxWallBackstop > std::chrono::milliseconds::zero());
    // No std::min here: ProcessRunnerWindows.cpp includes this header after <windows.h>, whose min macro
    // would take its place.
    auto const scaled = std::chrono::nanoseconds { timeout * WallBackstopFactor };
    auto const backstop =
        policy.maxWallBackstop < scaled ? std::chrono::nanoseconds { policy.maxWallBackstop } : scaled;
    return KillRule { .cpuBudget = timeout, .wallBackstop = backstop };
}

/// Judges a running child. Its CPU time alone never ends it earlier than the old wall-clock rule did: a child
/// busy on several threads spends its budget of CPU in a fraction of the budget's wall time, and runs on to
/// the budget's length of wall time before it is killed for it.
/// @param rule The run's rule.
/// @param cpuUsed The child's CPU time so far, or nullopt where the system never reported it.
/// @param wallElapsed The wall time since it started.
/// @return What to do with it.
[[nodiscard]] constexpr KillVerdict judge(KillRule const& rule,
                                          std::optional<std::chrono::nanoseconds> cpuUsed,
                                          std::chrono::nanoseconds wallElapsed) noexcept
{
    if (!cpuUsed)
        return wallElapsed >= rule.cpuBudget || wallElapsed >= rule.wallBackstop ? KillVerdict::DeadlinePassed
                                                                                 : KillVerdict::KeepRunning;
    if (*cpuUsed >= rule.cpuBudget && wallElapsed >= rule.cpuBudget)
        return KillVerdict::CpuBudgetSpent;
    if (wallElapsed >= rule.wallBackstop)
        return KillVerdict::WallBackstopPassed;
    return KillVerdict::KeepRunning;
}

/// Judges one child across the runner's looks at it, remembering its last CPU reading: a read that fails
/// once (an open() failing with EMFILE, a process the system briefly cannot inspect) leaves the child judged
/// by the reading before it, and only a child whose CPU time was never read is judged by wall time alone.
class ChildJudge
{
  public:
    /// @param rule The run's rule.
    explicit constexpr ChildJudge(KillRule const& rule) noexcept: _rule { rule } {}

    /// Takes one look at the child.
    /// @param cpuRead This look's reading of its CPU time, or nullopt where the read failed.
    /// @param wallElapsed The wall time since it started.
    /// @return What to do with it, judged by the last reading that succeeded.
    [[nodiscard]] constexpr KillVerdict look(std::optional<std::chrono::nanoseconds> cpuRead,
                                             std::chrono::nanoseconds wallElapsed) noexcept
    {
        if (cpuRead)
            _lastCpu = cpuRead;
        _lastWall = wallElapsed;
        return judge(_rule, _lastCpu, wallElapsed);
    }

    /// @return The last CPU reading that succeeded; nullopt while none has.
    [[nodiscard]] constexpr std::optional<std::chrono::nanoseconds> lastCpu() const noexcept
    {
        return _lastCpu;
    }

    /// @return The wall time of the last look.
    [[nodiscard]] constexpr std::chrono::nanoseconds lastWall() const noexcept { return _lastWall; }

  private:
    KillRule _rule;
    std::optional<std::chrono::nanoseconds> _lastCpu;
    std::chrono::nanoseconds _lastWall { 0 };
};

/// @param verdict A verdict that ends a child.
/// @return What its ProcessError says of the child.
[[nodiscard]] constexpr std::string_view killReasonOf(KillVerdict verdict) noexcept
{
    return KillTable.at(static_cast<std::size_t>(verdict)).reason;
}

/// What the ProcessError of a child the runner killed says.
/// @param program The child's program.
/// @param verdict The verdict that ended it.
/// @param judged Its judge, at the look that ended it: the CPU and the wall time it was judged by.
/// @return The detail: why, and on which readings.
[[nodiscard]] std::string killDetail(std::filesystem::path const& program,
                                     KillVerdict verdict,
                                     ChildJudge const& judged);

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
    /// uses @p timeout of CPU time is killed (once it ran @p timeout of wall time too), and so is one that
    /// takes WallBackstopFactor times @p timeout of wall time, or less where the runner bounds it
    /// (killRuleFor()): a program starved of the CPU is not killed for the wall time it waits.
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
    /// them by the system's clocks (systemChildCpuClock() and core::defaultSteadyClock()), with a backstop of
    /// WallBackstopFactor times each run's timeout, DefaultMaxWallBackstop at most (KillPolicy {}).
    /// @param scratchDirectory An existing directory the runner may create and remove files in.
    explicit ProcessRunner(std::filesystem::path scratchDirectory);

    /// A runner as above, whose backstops @p policy bounds.
    /// @param scratchDirectory An existing directory the runner may create and remove files in.
    /// @param policy The bound on every run's wall-clock backstop.
    ProcessRunner(std::filesystem::path scratchDirectory, KillPolicy policy);

    /// A runner as above, judging the processes it runs by @p clocks.
    /// @param scratchDirectory An existing directory the runner may create and remove files in.
    /// @param clocks A child's CPU time and the wall time; both outlive the runner.
    /// @param policy The bound on every run's wall-clock backstop.
    ProcessRunner(std::filesystem::path scratchDirectory, ProcessClocks clocks, KillPolicy policy);

    /// The bound on every run's backstop this runner was built with: what a caller's test reads, to know the
    /// runner it uses is the one it means to.
    /// @return The policy.
    [[nodiscard]] KillPolicy const& killPolicy() const noexcept { return _killPolicy; }

    /// @copydoc IProcessRunner::run
    [[nodiscard]] std::expected<ProcessResult, ProcessError> run(std::filesystem::path const& program,
                                                                 std::span<std::string const> arguments,
                                                                 std::chrono::milliseconds timeout) override;

  private:
    std::filesystem::path _scratchDirectory;
    IChildCpuClock const* _cpuClock; ///< A child's CPU time.
    core::IClock const* _wallClock;  ///< The wall time since a child started.
    KillPolicy _killPolicy;          ///< The bound on every run's backstop.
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
