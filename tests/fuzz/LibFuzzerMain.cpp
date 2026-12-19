// SPDX-License-Identifier: Apache-2.0
// The entry points libFuzzer's main calls, in the clang-fuzz presets, for every fuzz target
// (FuzzerEntry.hpp).
//
// The command line: LLVMFuzzerInitialize() answers -h and --help with the target's usage, and refuses any
// other option libFuzzer would not read, before it reads the command line (screenLibFuzzerCommandLine()).
//
// Ctrl+C: libFuzzer's handler of SIGINT and SIGTERM prints its final statistics and exits, allocating as it
// does so. It runs at whatever the target was doing, and when that was an allocation the handler waits for
// the allocator's lock its own thread holds: the run hangs with "run interrupted; exiting" printed, until
// SIGKILL. So the first input installs a handler of its own over libFuzzer's that only notes the signal, and
// every input hands a noted one back to libFuzzer's handler before and after it runs, where nothing holds the
// allocator: the run stops with libFuzzer's statistics and its exit status once the current input ends. A
// second signal before then (an input that runs on) exits at once, with the same status. Until the first
// input, from the start of the process to libFuzzer's first call (reading the corpus directories' names),
// libFuzzer's own handler is the one in place: it cannot be replaced earlier, as libFuzzer installs it after
// LLVMFuzzerInitialize(), and one it finds installed already it keeps instead of its own, which would leave
// no statistics to stop with.
#include <array>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <print>
#include <ranges>
#include <span>
#include <string_view>
#include <tuple>

#include <unistd.h>

#include "FuzzTools.hpp"
#include "FuzzerEntry.hpp"

namespace
{

/// The signals that stop a run.
constexpr auto StopSignals = std::to_array({ SIGINT, SIGTERM });

/// libFuzzer's -interrupted_exit_code by default: the status a stopped run exits with.
constexpr auto InterruptedExitCode = 72;

/// The stop signal noted, 0 while none is.
std::sig_atomic_t volatile notedStop = 0;

/// libFuzzer's handler of each StopSignals entry, at its index, which a noted signal is handed back to.
auto libFuzzerHandlers = std::array<struct sigaction, StopSignals.size()> {};

/// Installs noteStop() over libFuzzer's handlers, once.
auto deferral = std::once_flag {};

/// What a second stop signal prints, before the run exits at once.
constexpr auto SecondStop = std::string_view {
    "\n==isoline== a second stop signal: exiting at once, without libFuzzer's statistics\n"
};

extern "C" void noteStop(int signal)
{
    if (notedStop != 0)
    {
        std::ignore = ::write(STDERR_FILENO, SecondStop.data(), SecondStop.size());
        ::_exit(InterruptedExitCode);
    }
    notedStop = signal;
}

void installDeferral()
{
    struct sigaction action {};
    action.sa_handler = &noteStop;
    action.sa_flags = SA_RESTART;
    sigemptyset(&action.sa_mask);
    for (auto const index: std::views::iota(std::size_t { 0 }, StopSignals.size()))
        ::sigaction(StopSignals[index], &action, &libFuzzerHandlers[index]);
}

/// Hands a noted stop signal to libFuzzer's handler, which does not return.
void stopWhenNoted()
{
    auto const signal = static_cast<int>(notedStop);
    if (signal == 0)
        return;
    for (auto const index: std::views::iota(std::size_t { 0 }, StopSignals.size()))
        if (StopSignals[index] == signal)
            ::sigaction(signal, &libFuzzerHandlers[index], nullptr);
    std::ignore = std::raise(signal);
}

} // namespace

extern "C" int LLVMFuzzerInitialize(int* argc, char*** argv)
{
    auto const& entry = isoline::fuzz::thisFuzzer;
    auto const arguments = isoline::fuzz::argumentsOf(*argc, *argv);
    if (auto const screened = isoline::fuzz::screenLibFuzzerCommandLine(entry.tool, arguments); !screened)
        std::exit(isoline::fuzz::reportEarlyExit(screened.error()));
    // A fuzz-table row's flags (FuzzRowOptions.hpp), which libFuzzer leaves alone and passes to -fork's
    // children.
    auto const split = isoline::fuzz::splitRowFlags(arguments);
    if (auto const used = isoline::fuzz::checkRowFlagUse(entry, split.rowFlags); !used)
        std::exit(
            isoline::fuzz::reportEarlyExit(isoline::fuzz::commandLineRefusal(entry.tool, used.error())));
    if (auto const ready = entry.initialize(split.rowFlags); !ready)
    {
        std::println(stderr, "{}: {}", isoline::fuzz::fuzzToolRow(entry.tool).name, ready.error());
        std::exit(isoline::fuzz::ExitUsage);
    }
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(uint8_t const* data, std::size_t size)
{
    std::call_once(deferral, &installDeferral);
    stopWhenNoted();
    if (auto const finding = isoline::fuzz::thisFuzzer.run(std::as_bytes(std::span { data, size })); !finding)
    {
        std::print(stderr, "{}", finding.error());
        __builtin_trap();
    }
    stopWhenNoted();
    return 0;
}
