// SPDX-License-Identifier: Apache-2.0
#include <core/Clock.hpp>
#include <core/Environment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ProcessRunner.hpp"

using namespace isoline::differential;

namespace
{

/// The child, built beside the test: CMake names it in ISOLINE_DIFFERENTIAL_CHILD.
[[nodiscard]] std::filesystem::path child()
{
    auto const path = core::LiveEnvironment {}.get("ISOLINE_DIFFERENTIAL_CHILD");
    if (!path)
        SKIP("ISOLINE_DIFFERENTIAL_CHILD is not set");
    return std::filesystem::path { *path };
}

/// A directory of this build's own, which no other run shares: where a runner keeps its outputs.
[[nodiscard]] std::filesystem::path scratch()
{
    auto const directory = std::filesystem::current_path() / "process-runner-scratch";
    std::filesystem::create_directories(directory);
    return directory;
}

/// Long enough for any child that ends on its own, under a sanitizer or an emulator.
constexpr auto Generous = std::chrono::milliseconds { 60'000 };

/// The CPU budget of the tests that judge a child by its clocks.
constexpr auto Budget = std::chrono::milliseconds { 200 };

/// A child's CPU time as a test's clock reports it: a share of the wall time since the clock was made.
class ShareOfWallTime final: public IChildCpuClock
{
  public:
    /// @param wall The wall clock; outlives this one.
    /// @param divisor The share of the wall time the child gets: 1 for a busy child, 20 for a starved one.
    ShareOfWallTime(core::IClock const& wall, int divisor) noexcept:
        _wall { &wall }, _start { wall.now() }, _divisor { divisor }
    {
    }

    [[nodiscard]] std::optional<std::chrono::nanoseconds> cpuTimeOf(
        ChildProcess /*child*/) const noexcept override
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(_wall->now() - _start) / _divisor;
    }

  private:
    core::IClock const* _wall;
    core::SteadyTimePoint _start;
    int _divisor;
};

/// A child's CPU time where the system does not report it.
class UnknownCpuTime final: public IChildCpuClock
{
  public:
    [[nodiscard]] std::optional<std::chrono::nanoseconds> cpuTimeOf(
        ChildProcess /*child*/) const noexcept override
    {
        return std::nullopt;
    }
};

/// One row of the kill rule's table test.
struct JudgedCase
{
    std::optional<std::chrono::nanoseconds> cpu; ///< What the child used of the CPU, where it is known.
    std::chrono::nanoseconds wall;               ///< The wall time since it started.
    KillVerdict expected;                        ///< What the rule says.
};

} // namespace

TEST_CASE("ProcessRunner.judgesByCpuTimeWithAWallClockBackstop")
{
    using namespace std::chrono_literals;
    auto const rule = killRuleFor(Budget);
    CHECK(rule.cpuBudget == Budget);
    CHECK(rule.wallBackstop == Budget * WallBackstopFactor);
    auto const cases = std::to_array<JudgedCase>({
        { .cpu = 0ms, .wall = 0ms, .expected = KillVerdict::KeepRunning },
        // Starved: far past the budget in wall time, within it in CPU time.
        { .cpu = 199ms, .wall = 1'999ms, .expected = KillVerdict::KeepRunning },
        { .cpu = 200ms, .wall = 300ms, .expected = KillVerdict::CpuBudgetSpent },
        // Blocked: no CPU used, past the backstop.
        { .cpu = 10ms, .wall = 2'000ms, .expected = KillVerdict::WallBackstopPassed },
        // Both: the CPU rule names it.
        { .cpu = 250ms, .wall = 2'500ms, .expected = KillVerdict::CpuBudgetSpent },
        // Unknown CPU time: judged by wall time against the budget, as every child was before.
        { .cpu = std::nullopt, .wall = 199ms, .expected = KillVerdict::KeepRunning },
        { .cpu = std::nullopt, .wall = 200ms, .expected = KillVerdict::DeadlinePassed },
    });
    for (auto const& judged: cases)
    {
        INFO("cpu " << (judged.cpu ? judged.cpu->count() : -1) << " ns, wall " << judged.wall.count()
                    << " ns");
        CHECK(judge(rule, judged.cpu, judged.wall) == judged.expected);
    }
    // Every verdict that ends a child says why; the one that does not, says nothing.
    for (auto const& row: KillTable)
        CHECK(row.reason.empty() == (row.verdict == KillVerdict::KeepRunning));
}

TEST_CASE("ProcessRunner.letsAStarvedChildRunPastItsBudgetInWallTime")
{
    // A nap of 600 ms against a 200 ms budget, which the wall-clock deadline ended at 200 ms. Starved, the
    // child uses a twentieth of its wall time: within its budget until the backstop, at 2 s.
    auto const program = child();
    auto const wall = core::SteadyClock {};
    auto const cpu = ShareOfWallTime { wall, 20 };
    auto runner = ProcessRunner { scratch(), ProcessClocks { .cpu = cpu, .wall = wall } };
    auto const result = runner.run(program, std::vector<std::string> { "nap" }, Budget);
    REQUIRE(result.has_value());
    CHECK(result->exitCode == 0);
    CHECK(std::filesystem::is_empty(scratch()));
}

TEST_CASE("ProcessRunner.killsABusyChildOnItsCpuTime")
{
    auto const program = child();
    auto const wall = core::SteadyClock {};
    auto const cpu = ShareOfWallTime { wall, 1 };
    auto runner = ProcessRunner { scratch(), ProcessClocks { .cpu = cpu, .wall = wall } };
    auto const result = runner.run(program, std::vector<std::string> { "sleep" }, Budget);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().kind == ProcessErrorKind::TimedOut);
    CHECK(result.error().detail.find("CPU time") != std::string::npos);
    CHECK(std::filesystem::is_empty(scratch()));
}

TEST_CASE("ProcessRunner.judgesByWallTimeWhereTheCpuTimeIsUnknown")
{
    auto const program = child();
    auto const wall = core::SteadyClock {};
    auto const cpu = UnknownCpuTime {};
    auto runner = ProcessRunner { scratch(), ProcessClocks { .cpu = cpu, .wall = wall } };
    auto const result = runner.run(program, std::vector<std::string> { "nap" }, Budget);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().kind == ProcessErrorKind::TimedOut);
    CHECK(result.error().detail.find("deadline") != std::string::npos);
}

TEST_CASE("ProcessRunner.killsASpinningChild")
{
    // The system's clocks: the child spins for a minute and is killed long before, on its CPU time where the
    // system reports it, else at its deadline.
    auto const program = child();
    auto runner = ProcessRunner { scratch() };
    auto const started = std::chrono::steady_clock::now();
    auto const result = runner.run(program, std::vector<std::string> { "spin" }, Budget);
    auto const took = std::chrono::steady_clock::now() - started;
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().kind == ProcessErrorKind::TimedOut);
    CHECK(took < std::chrono::seconds { 30 });
    CHECK(std::filesystem::is_empty(scratch()));
}

TEST_CASE("ProcessRunner.systemCpuClockReadsAProcess")
{
    // This process's own CPU time, through the clock that reads a child's. It spins until the clock reports
    // 100 ms more: a single thread cannot use that in less wall time, so a clock in the wrong unit (Mach time
    // read as nanoseconds, ticks as microseconds) shows as too little wall time, or as never getting there.
    using namespace std::chrono_literals;
    auto const& clock = systemChildCpuClock();
    auto const before = clock.cpuTimeOf(thisProcess());
    if (!before)
        SKIP("the system reports no process's CPU time here");
    auto const started = std::chrono::steady_clock::now();
    auto const giveUp = started + 30s;
    auto now = clock.cpuTimeOf(thisProcess());
    while (now && *now - *before < 100ms && std::chrono::steady_clock::now() < giveUp)
        now = clock.cpuTimeOf(thisProcess());
    auto const took = std::chrono::steady_clock::now() - started;
    REQUIRE(now.has_value());
    CHECK(*now - *before >= 100ms);
    // Clock granularity (a 10 ms tick on Linux) and the clock's own reads: some slack below 100 ms.
    CHECK(took >= 80ms);
}

TEST_CASE("ProcessRunner.runsAProgramToItsEnd")
{
    auto const program = child();
    auto runner = ProcessRunner { scratch() };
    // Arguments a shell or a command-line split would change: spaces, quotes, backslashes, an empty one.
    auto const arguments =
        std::vector<std::string> { "3", "plain", "two words", "a \"quoted\" one", "back\\slash\\", "" };
    auto const result = runner.run(program, arguments, Generous);
    REQUIRE(result.has_value());
    CHECK(result->exitCode == 3);
    // Windows' C runtime writes each newline of a text stream as CR LF.
    auto output = result->standardOutput;
    std::erase(output, '\r');
    CHECK(output == "plain\ntwo words\na \"quoted\" one\nback\\slash\\\n\n");
    CHECK(result->standardError == "to standard error");
    // Its output files are gone.
    CHECK(std::filesystem::is_empty(scratch()));

    auto const success = runner.run(program, std::vector<std::string> { "0" }, Generous);
    REQUIRE(success.has_value());
    CHECK(success->exitCode == 0);
    CHECK(success->standardOutput.empty());
}

TEST_CASE("ProcessRunner.reportsAProgramThatDoesNotStart")
{
    auto runner = ProcessRunner { scratch() };
    auto const result = runner.run(scratch() / "no-such-program", {}, Generous);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().kind == ProcessErrorKind::NotStarted);
    CHECK_FALSE(result.error().detail.empty());
    CHECK(std::filesystem::is_empty(scratch()));
}

TEST_CASE("ProcessRunner.reportsAProgramThatAborts")
{
    auto const program = child();
    auto runner = ProcessRunner { scratch() };
    auto const result = runner.run(program, std::vector<std::string> { "abort" }, Generous);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().kind == ProcessErrorKind::Killed);
    CHECK(std::filesystem::is_empty(scratch()));
}

TEST_CASE("ProcessRunner.killsAProgramPastItsDeadline")
{
    // The child sleeps a minute, blocked, using no CPU: the runner ends it at its wall-clock backstop, ten
    // budgets of a tenth of a second, long before.
    auto const program = child();
    auto runner = ProcessRunner { scratch() };
    auto const started = std::chrono::steady_clock::now();
    auto const result =
        runner.run(program, std::vector<std::string> { "sleep" }, std::chrono::milliseconds { 100 });
    auto const took = std::chrono::steady_clock::now() - started;
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().kind == ProcessErrorKind::TimedOut);
    CHECK(result.error().detail.find("backstop") != std::string::npos);
    CHECK(took < std::chrono::seconds { 30 });
    CHECK(std::filesystem::is_empty(scratch()));
}
