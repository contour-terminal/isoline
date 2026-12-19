// SPDX-License-Identifier: Apache-2.0
// The child ProcessRunner_test runs. Its first argument says what it does:
// - a number: it prints each argument after the first on a line of its own to standard output, "to
//   standard error" to standard error, and exits with that status;
// - "abort": it ends abnormally (ChildAbort.hpp: a signal on POSIX, a fail-fast status on Windows);
// - "sleep": it sleeps a minute, blocked: for the runner to kill it at its wall-clock backstop;
// - "spin": it keeps a CPU busy for a minute: for the runner to kill it on its CPU time;
// - "nap": it sleeps NapTime and exits with status 0: a child that runs past its CPU budget's length in wall
//   time while using almost no CPU, as a starved one does;
// - "work": it uses WorkTime of CPU time and exits with status 0: a child that a test starves of the CPU, for
//   it to run past its CPU budget's length in wall time while staying within the budget.
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <print>
#include <span>
#include <string_view>
#include <thread>

#include "ChildAbort.hpp"

namespace
{
/// How long "nap" sleeps: past the tests' CPU budgets, within their wall-clock backstops.
constexpr auto NapTime = std::chrono::milliseconds { 600 };

/// How much CPU time "work" uses: half the tests' CPU budget.
constexpr auto WorkTime = std::chrono::milliseconds { 100 };

void sleepAMinute()
{
    std::this_thread::sleep_for(std::chrono::minutes { 1 });
}

void spinAMinute()
{
    auto const end = std::chrono::steady_clock::now() + std::chrono::minutes { 1 };
    // Volatile, so that the loop is not folded away: the child must use the CPU, not only wait.
    auto volatile turns = uint64_t { 0 };
    while (std::chrono::steady_clock::now() < end)
        turns = turns + 1;
}

void nap()
{
    std::this_thread::sleep_for(NapTime);
}

void work()
{
    // std::clock() is this process's CPU time (on POSIX; Windows' counts wall time, which only lengthens
    // the work).
    auto const start = std::clock();
    auto const ticks = static_cast<std::clock_t>(WorkTime.count() * CLOCKS_PER_SEC / 1000);
    while (std::clock() - start < ticks)
    {
    }
}

/// What the child does for a named first argument.
struct Mode
{
    std::string_view name;
    void (*run)();
};
constexpr auto Modes = std::to_array<Mode>({
    { .name = "abort", .run = &isoline::differential::testing::endAbnormally },
    { .name = "sleep", .run = &sleepAMinute },
    { .name = "spin", .run = &spinAMinute },
    { .name = "nap", .run = &nap },
    { .name = "work", .run = &work },
});
} // namespace

int main(int argc, char const* argv[])
{
    auto const arguments = std::span<char const* const> { argv, static_cast<std::size_t>(argc) }.subspan(1);
    auto status = 0;
    if (!arguments.empty())
    {
        auto const first = std::string_view { arguments.front() };
        if (auto const mode = std::ranges::find(Modes, first, &Mode::name); mode != Modes.end())
        {
            mode->run();
            return 0;
        }
        std::from_chars(first.data(), first.data() + first.size(), status);
        for (auto const* argument: arguments.subspan(1))
            std::println("{}", argument);
    }
    std::print(stderr, "to standard error");
    return status;
}
