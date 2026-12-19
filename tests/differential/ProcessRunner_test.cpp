// SPDX-License-Identifier: Apache-2.0
#include <core/Clock.hpp>
#include <core/Environment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef __linux__
    #include <cstddef>
    #include <exception>
    #include <expected>
    #include <ranges>
    #include <thread>

    #include <sched.h>
    #include <unistd.h>
#endif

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

/// A child's CPU time where the system reports it once and never again: a read that fails after one that
/// worked, as an open() failing with EMFILE in a busy fuzzer would.
class ReadsOnce final: public IChildCpuClock
{
  public:
    [[nodiscard]] std::optional<std::chrono::nanoseconds> cpuTimeOf(
        ChildProcess /*child*/) const noexcept override
    {
        if (_reads.fetch_add(1) == 0)
            return std::chrono::nanoseconds { 0 };
        return std::nullopt;
    }

  private:
    mutable std::atomic<int> _reads = 0;
};

/// A child's CPU time where it uses none: blocked.
class NoCpuTime final: public IChildCpuClock
{
  public:
    [[nodiscard]] std::optional<std::chrono::nanoseconds> cpuTimeOf(
        ChildProcess /*child*/) const noexcept override
    {
        return std::chrono::nanoseconds { 0 };
    }
};

/// A wall clock that moves a second on at each read: a runner's look at it is a second of wall time, so that
/// the wall time it kills a child at is the backstop it applied, to the second, and not a sleep's.
class SecondPerRead final: public core::IClock
{
  public:
    [[nodiscard]] core::SteadyTimePoint now() const noexcept override
    {
        return core::SteadyTimePoint {} + std::chrono::seconds { _reads.fetch_add(1) };
    }

  private:
    mutable std::atomic<int64_t> _reads = 0;
};

#ifdef __linux__
/// How many busy threads share the starved child's CPU with it: it gets 1 / (BusyThreadCount + 1) of it.
constexpr auto BusyThreadCount = 3;

/// Threads that keep the CPU they are started on busy until their scope ends, each at the priority and on the
/// CPUs of the thread that started them.
class BusyThreads
{
  public:
    /// @param count How many to start.
    explicit BusyThreads(int count)
    {
        try
        {
            for ([[maybe_unused]] auto const index: std::views::iota(0, count))
                _threads.emplace_back([this] {
                    auto volatile turns = uint64_t { 0 };
                    while (!_stop.test(std::memory_order_relaxed))
                        turns = turns + 1;
                });
        }
        catch (...)
        {
            stop();
            throw;
        }
    }
    ~BusyThreads() { stop(); }
    BusyThreads(BusyThreads const&) = delete;
    BusyThreads(BusyThreads&&) = delete;
    BusyThreads& operator=(BusyThreads const&) = delete;
    BusyThreads& operator=(BusyThreads&&) = delete;

  private:
    /// Stops and joins every thread started.
    void stop() noexcept
    {
        _stop.test_and_set(std::memory_order_relaxed);
        for (auto& thread: _threads)
            thread.join();
        _threads.clear();
    }

    std::atomic_flag _stop;
    std::vector<std::thread> _threads;
};
#endif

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
    auto const rule = killRuleFor(Budget, KillPolicy {});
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
        // Busy on several threads, its CPU time outruns the wall time: never killed before the old rule did.
        { .cpu = 400ms, .wall = 100ms, .expected = KillVerdict::KeepRunning },
        { .cpu = 400ms, .wall = 200ms, .expected = KillVerdict::CpuBudgetSpent },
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

TEST_CASE("ProcessRunner.boundsTheBackstopByItsPolicy")
{
    using namespace std::chrono_literals;
    // The factor alone, the policy's bound below it, and a bound above it, which changes nothing.
    CHECK(killRuleFor(Budget, KillPolicy {}).wallBackstop == 2s);
    // The default ceiling: min(WallBackstopFactor × timeout, DefaultMaxWallBackstop). The threads fuzzer's
    // 5 s keeps its 50 s; the Wasmtime oracle's default 60 s (10 s and its 50 s grace) gets 120 s, not 600 s.
    CHECK(KillPolicy {}.maxWallBackstop == DefaultMaxWallBackstop);
    CHECK(killRuleFor(5s, KillPolicy {}).wallBackstop == 50s);
    CHECK(killRuleFor(12s, KillPolicy {}).wallBackstop == 120s);
    CHECK(killRuleFor(60s, KillPolicy {}).wallBackstop == 120s);
    CHECK(killRuleFor(Budget, KillPolicy { .maxWallBackstop = 1s }).wallBackstop == 1s);
    CHECK(killRuleFor(Budget, KillPolicy { .maxWallBackstop = 5s }).wallBackstop == 2s);
    CHECK(killRuleFor(Budget, KillPolicy { .maxWallBackstop = 1s }).cpuBudget == Budget);
}

TEST_CASE("ProcessRunner.judgesByTheLastCpuReadingThatSucceeded")
{
    using namespace std::chrono_literals;
    struct Look
    {
        std::optional<std::chrono::nanoseconds> cpu; ///< This look's reading; nullopt where it failed.
        std::chrono::nanoseconds wall;               ///< The wall time at it.
        KillVerdict expected;                        ///< What the judge says.
    };
    auto const runs = std::to_array<std::vector<Look>>({
        // One failed read past the budget in wall time: judged by the reading before, not killed at the
        // deadline; the backstop still ends it.
        { { .cpu = 50ms, .wall = 100ms, .expected = KillVerdict::KeepRunning },
          { .cpu = std::nullopt, .wall = 300ms, .expected = KillVerdict::KeepRunning },
          { .cpu = std::nullopt, .wall = 1'999ms, .expected = KillVerdict::KeepRunning },
          { .cpu = std::nullopt, .wall = 2'000ms, .expected = KillVerdict::WallBackstopPassed } },
        // A reading after the failed ones replaces the one before them.
        { { .cpu = 50ms, .wall = 100ms, .expected = KillVerdict::KeepRunning },
          { .cpu = std::nullopt, .wall = 300ms, .expected = KillVerdict::KeepRunning },
          { .cpu = 250ms, .wall = 350ms, .expected = KillVerdict::CpuBudgetSpent } },
        // Never read: the wall-clock rule against the budget.
        { { .cpu = std::nullopt, .wall = 199ms, .expected = KillVerdict::KeepRunning },
          { .cpu = std::nullopt, .wall = 200ms, .expected = KillVerdict::DeadlinePassed } },
    });
    for (auto const& run: runs)
    {
        auto judged = ChildJudge { killRuleFor(Budget, KillPolicy {}) };
        for (auto const& look: run)
        {
            INFO("cpu " << (look.cpu ? look.cpu->count() : -1) << " ns, wall " << look.wall.count() << " ns");
            CHECK(judged.look(look.cpu, look.wall) == look.expected);
            CHECK(judged.lastWall() == look.wall);
        }
    }
    auto judged = ChildJudge { killRuleFor(Budget, KillPolicy {}) };
    CHECK(judged.look(std::nullopt, 10ms) == KillVerdict::KeepRunning);
    CHECK_FALSE(judged.lastCpu().has_value());
    CHECK(judged.look(30ms, 20ms) == KillVerdict::KeepRunning);
    CHECK(judged.look(std::nullopt, 30ms) == KillVerdict::KeepRunning);
    CHECK(judged.lastCpu() == 30ms);
}

TEST_CASE("ProcessRunner.killsABlockedChildAtTheBackstopItApplies")
{
    // A blocked child, on a wall clock that moves a second per look: the runner kills it at the wall time of
    // its backstop, which its detail reports.
    struct Applied
    {
        KillPolicy policy;                 ///< The runner's policy.
        std::chrono::milliseconds timeout; ///< The run's timeout.
        std::string_view wall;             ///< The wall time it kills the child at.
    };
    using namespace std::chrono_literals;
    auto const cases = std::to_array<Applied>({
        { .policy = KillPolicy {}, .timeout = 1s, .wall = "(0ms of CPU in 10000ms of wall time)" },
        { .policy = KillPolicy { .maxWallBackstop = 3s },
          .timeout = 1s,
          .wall = "(0ms of CPU in 3000ms of wall time)" },
        { .policy = KillPolicy { .maxWallBackstop = 60s },
          .timeout = 1s,
          .wall = "(0ms of CPU in 10000ms of wall time)" },
        // The default ceiling, under the Wasmtime oracle's default timeout and grace: 120 s, not 600 s.
        { .policy = KillPolicy {}, .timeout = 60s, .wall = "(0ms of CPU in 120000ms of wall time)" },
    });
    auto const program = child();
    for (auto const& applied: cases)
    {
        auto const wall = SecondPerRead {};
        auto const cpu = NoCpuTime {};
        auto runner = ProcessRunner { scratch(), ProcessClocks { .cpu = cpu, .wall = wall }, applied.policy };
        auto const result = runner.run(program, std::vector<std::string> { "sleep" }, applied.timeout);
        REQUIRE_FALSE(result.has_value());
        INFO(result.error().detail);
        CHECK(result.error().kind == ProcessErrorKind::TimedOut);
        CHECK(result.error().detail.contains(killReasonOf(KillVerdict::WallBackstopPassed)));
        CHECK(result.error().detail.contains(applied.wall));
        CHECK(std::filesystem::is_empty(scratch()));
    }
}

TEST_CASE("ProcessRunner.letsAStarvedChildRunPastItsBudgetInWallTime")
{
    // A nap of 600 ms against a 200 ms budget, which the wall-clock deadline ended at 200 ms. Starved, the
    // child uses a twentieth of its wall time: within its budget until the backstop, at 2 s.
    auto const program = child();
    auto const wall = core::SteadyClock {};
    auto const cpu = ShareOfWallTime { wall, 20 };
    auto runner = ProcessRunner { scratch(), ProcessClocks { .cpu = cpu, .wall = wall }, KillPolicy {} };
    auto const result = runner.run(program, std::vector<std::string> { "nap" }, Budget);
    REQUIRE(result.has_value());
    CHECK(result->exitCode == 0);
    CHECK(std::filesystem::is_empty(scratch()));
}

TEST_CASE("ProcessRunner.keepsTheLastCpuReadingWhenAReadFails")
{
    // One reading of no CPU time, then none: the child is judged by that reading, not by the wall time
    // against its budget, and its nap of 600 ms ends well within the backstop.
    auto const program = child();
    auto const wall = core::SteadyClock {};
    auto const cpu = ReadsOnce {};
    auto runner = ProcessRunner { scratch(), ProcessClocks { .cpu = cpu, .wall = wall }, KillPolicy {} };
    auto const result = runner.run(program, std::vector<std::string> { "nap" }, Budget);
    REQUIRE(result.has_value());
    CHECK(result->exitCode == 0);
    CHECK(std::filesystem::is_empty(scratch()));
}

TEST_CASE("ProcessRunner.letsARealStarvedChildFinish")
{
#ifdef __linux__
    // The system's clocks and a child that really is starved: a thread of this test, pinned to one CPU with
    // BusyThreadCount busy threads beside it, runs the child, which inherits the CPU and the priority they
    // all share, and so gets a quarter of that CPU whatever the priority is (nice 19 and SCHED_IDLE too). Its
    // 100 ms of work takes some 400 ms of wall time against a 200 ms budget: the wall-clock deadline killed
    // it; its CPU time spares it.
    auto const program = child();
    struct Outcome
    {
        std::expected<ProcessResult, ProcessError> result;
        std::chrono::steady_clock::duration took;
    };
    // Empty where the thread could not be pinned to one CPU.
    auto outcome = std::optional<Outcome> {};
    // What the thread threw: reported here, rather than ending the test binary in std::terminate.
    auto failure = std::exception_ptr {};
    std::thread { [&] {
        try
        {
            // sched_setaffinity() of a thread on Linux is the thread's own, and the threads and children it
            // starts inherit it.
            auto const cpu = ::sched_getcpu();
            auto mask = cpu_set_t {};
            CPU_ZERO(&mask);
            if (cpu >= 0)
                CPU_SET(static_cast<std::size_t>(cpu), &mask);
            if (cpu < 0 || ::sched_setaffinity(0, sizeof(mask), &mask) != 0)
                return;
            auto const busy = BusyThreads { BusyThreadCount };
            auto runner = ProcessRunner { scratch() };
            auto const started = std::chrono::steady_clock::now();
            auto result = runner.run(program, std::vector<std::string> { "work" }, Budget);
            outcome.emplace(
                Outcome { .result = std::move(result), .took = std::chrono::steady_clock::now() - started });
        }
        catch (...)
        {
            failure = std::current_exception();
        }
    } }.join();
    if (failure)
        std::rethrow_exception(failure);
    if (!outcome)
        SKIP("this thread cannot be pinned to one CPU");
    INFO("took " << std::chrono::duration_cast<std::chrono::milliseconds>(outcome->took).count() << " ms");
    // Not starved after all (a scheduler that shares the CPU otherwise): nothing is shown. A child the runner
    // killed took its budget's length of wall time at least, and is not skipped.
    if (outcome->took <= Budget)
        SKIP("the child was not starved: it took no longer than its budget");
    // Starved below what the backstop allows, by load from outside the test on its CPU: the runner did as
    // designed. A kill on its CPU time or at its deadline is what would be the runner's fault.
    if (!outcome->result
        && outcome->result.error().detail.contains(killReasonOf(KillVerdict::WallBackstopPassed)))
        SKIP("starved below what the backstop allows, by load outside the test: "
             + outcome->result.error().detail);
    INFO((outcome->result.has_value() ? std::string {} : outcome->result.error().detail));
    REQUIRE(outcome->result.has_value());
    CHECK(outcome->result->exitCode == 0);
    CHECK(std::filesystem::is_empty(scratch()));
#else
    SKIP("starving a child takes pinning it to one CPU, which only Linux's sched_setaffinity() does here");
#endif
}

TEST_CASE("ProcessRunner.killsABusyChildOnItsCpuTime")
{
    auto const program = child();
    auto const wall = core::SteadyClock {};
    auto const cpu = ShareOfWallTime { wall, 1 };
    auto runner = ProcessRunner { scratch(), ProcessClocks { .cpu = cpu, .wall = wall }, KillPolicy {} };
    auto const result = runner.run(program, std::vector<std::string> { "sleep" }, Budget);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().kind == ProcessErrorKind::TimedOut);
    CHECK(result.error().detail.contains(killReasonOf(KillVerdict::CpuBudgetSpent)));
    CHECK(std::filesystem::is_empty(scratch()));
}

TEST_CASE("ProcessRunner.judgesByWallTimeWhereTheCpuTimeIsUnknown")
{
    auto const program = child();
    auto const wall = core::SteadyClock {};
    auto const cpu = UnknownCpuTime {};
    auto runner = ProcessRunner { scratch(), ProcessClocks { .cpu = cpu, .wall = wall }, KillPolicy {} };
    auto const result = runner.run(program, std::vector<std::string> { "nap" }, Budget);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().kind == ProcessErrorKind::TimedOut);
    CHECK(result.error().detail.contains("deadline"));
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
    // Where the system reports a process's CPU time, the child's must be read too: a reader that fails for a
    // child would end it at its deadline instead, and pass the check above.
    if (systemChildCpuClock().cpuTimeOf(thisProcess()))
        CHECK(result.error().detail.contains(killReasonOf(KillVerdict::CpuBudgetSpent)));
    CHECK(took < std::chrono::seconds { 30 });
    CHECK(std::filesystem::is_empty(scratch()));
}

TEST_CASE("ProcessRunner.systemCpuClockReadsAProcess")
{
    // This process's own CPU time, through the clock that reads a child's. It spins until the clock reports
    // 100 ms more: a single thread cannot use that in less wall time, so a clock in the wrong unit (Mach time
    // read as nanoseconds, ticks as microseconds) shows as too little wall time, or as never getting there.
    //
    // qemu-user answers a process's reads of its own /proc/self/stat and /proc/<its pid>/stat itself, with
    // every CPU time 0, while another process's come from the host kernel: a child's advance, this process's
    // never do. A reading that has not moved once in ten times the work's wall time is that, and this test
    // cannot run there; the clock still reads children, which ProcessRunner.killsASpinningChild proves by the
    // reason the child is killed for.
    using namespace std::chrono_literals;
    auto const& clock = systemChildCpuClock();
    auto const before = clock.cpuTimeOf(thisProcess());
    if (!before)
        SKIP("the system reports no process's CPU time here");
    auto const started = std::chrono::steady_clock::now();
    auto const stuckAfter = started + 1s;
    auto const giveUp = started + 30s;
    auto now = clock.cpuTimeOf(thisProcess());
    while (now && *now - *before < 100ms && std::chrono::steady_clock::now() < giveUp)
    {
        if (*now == *before && std::chrono::steady_clock::now() >= stuckAfter)
            SKIP("this process's own CPU time reads "
                 << now->count() << " ns and does not advance (qemu-user reports it so)");
        now = clock.cpuTimeOf(thisProcess());
    }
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

TEST_CASE("ProcessRunner.killsABlockedProgramAtItsBackstop")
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
    CHECK(result.error().detail.contains("backstop"));
    CHECK(took < std::chrono::seconds { 30 });
    CHECK(std::filesystem::is_empty(scratch()));
}
