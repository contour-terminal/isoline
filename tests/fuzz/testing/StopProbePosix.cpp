// SPDX-License-Identifier: Apache-2.0
// stopAfter() on POSIX systems: fork and execv, standard input from /dev/null, both outputs to one file,
// SIGINT or SIGTERM after the delay, and SIGKILL past the deadline.
#include <sys/stat.h>
#include <sys/wait.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

#include "StopProbe.hpp"

namespace isoline::fuzz::testing
{

namespace
{
    /// The status a child that could not execute its program exits with, as a shell's does.
    constexpr auto CannotExecute = 127;
    /// How long the probe sleeps between two looks at the child.
    constexpr auto Pause = std::chrono::milliseconds { 10 };

    /// The result of a wait status.
    [[nodiscard]] StopResult resultOf(int status, std::optional<std::chrono::microseconds> afterRequest)
    {
        if (WIFSIGNALED(status))
            return StopResult { .end = StopEnd::Signalled,
                                .status = WTERMSIG(status),
                                .afterRequest = afterRequest,
                                .output = {} };
        return StopResult {
            .end = StopEnd::Exited, .status = WEXITSTATUS(status), .afterRequest = afterRequest, .output = {}
        };
    }

    /// Waits for @p child until @p until.
    /// @return Its wait status, or nothing while it still runs.
    [[nodiscard]] std::optional<int> waitUntil(pid_t child, std::chrono::steady_clock::time_point until)
    {
        while (true)
        {
            auto status = 0;
            auto const waited = ::waitpid(child, &status, WNOHANG);
            if (waited == child)
                return status;
            if (waited < 0 && errno != EINTR)
                return std::nullopt;
            if (std::chrono::steady_clock::now() >= until)
                return std::nullopt;
            std::this_thread::sleep_for(Pause);
        }
    }

    /// Everything @p path holds; empty where it cannot be read. Read with read(2), not a stream: GCC 14 at
    /// -O2 reports a null dereference inside std::basic_streambuf for an istreambuf_iterator over a file.
    [[nodiscard]] std::string contentsOf(std::filesystem::path const& path)
    {
        auto contents = std::string {};
        auto const descriptor = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (descriptor < 0)
            return contents;
        auto buffer = std::array<char, 4096> {};
        while (true)
        {
            auto const count = ::read(descriptor, buffer.data(), buffer.size());
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0)
                break;
            contents.append(buffer.data(), static_cast<std::size_t>(count));
        }
        ::close(descriptor);
        return contents;
    }
} // namespace

std::expected<StopResult, StopProbeError> stopAfter(std::filesystem::path const& program,
                                                    std::span<std::string const> arguments,
                                                    std::filesystem::path const& outputFile,
                                                    StopRequest request,
                                                    std::chrono::milliseconds delay,
                                                    std::chrono::milliseconds deadline)
{
    // Everything the child needs is made before fork(): after it, the child calls only what is
    // async-signal-safe.
    auto argumentVector = std::vector<char*> {};
    auto programName = program.string();
    auto storage = std::vector<std::string> { arguments.begin(), arguments.end() };
    argumentVector.push_back(programName.data());
    for (auto& argument: storage)
        argumentVector.push_back(argument.data());
    argumentVector.push_back(nullptr);
    auto const output = ::open(outputFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (output < 0)
        return std::unexpected { StopProbeError {
            .kind = StopProbeErrorKind::NotStarted,
            .detail = std::format(
                "cannot write {}: {}", outputFile.string(), std::generic_category().message(errno)) } };
    auto unblocked = sigset_t {};
    sigemptyset(&unblocked);
    struct sigaction byDefault {};
    byDefault.sa_handler = SIG_DFL;
    sigemptyset(&byDefault.sa_mask);
    auto const child = ::fork();
    if (child == 0)
    {
        // As a terminal's foreground job: a shell without job control starts a background job with SIGINT
        // ignored, which the child would inherit.
        ::sigaction(SIGINT, &byDefault, nullptr);
        ::sigaction(SIGTERM, &byDefault, nullptr);
        ::pthread_sigmask(SIG_SETMASK, &unblocked, nullptr);
        auto const input = ::open("/dev/null", O_RDONLY);
        if (input >= 0)
            ::dup2(input, STDIN_FILENO);
        ::dup2(output, STDOUT_FILENO);
        ::dup2(output, STDERR_FILENO);
        ::execv(programName.c_str(), argumentVector.data());
        ::_exit(CannotExecute);
    }
    ::close(output);
    if (child < 0)
        return std::unexpected { StopProbeError {
            .kind = StopProbeErrorKind::NotStarted,
            .detail = std::format(
                "cannot fork for {}: {}", program.string(), std::generic_category().message(errno)) } };
    auto const start = std::chrono::steady_clock::now();
    if (auto const early = waitUntil(child, start + delay))
    {
        auto result = resultOf(*early, std::nullopt);
        result.output = contentsOf(outputFile);
        return result;
    }
    ::kill(child, request == StopRequest::Interrupt ? SIGINT : SIGTERM);
    auto const requested = std::chrono::steady_clock::now();
    auto const status = waitUntil(child, requested + deadline);
    auto const taken =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - requested);
    auto result =
        StopResult { .end = StopEnd::StillRunning, .status = 0, .afterRequest = taken, .output = {} };
    if (status)
        result = resultOf(*status, taken);
    else
    {
        ::kill(child, SIGKILL);
        auto ignored = 0;
        ::waitpid(child, &ignored, 0);
    }
    result.output = contentsOf(outputFile);
    return result;
}

std::expected<void, StopProbeError> makeBlockingInput(std::filesystem::path const& path)
{
    if (::mkfifo(path.c_str(), 0600) != 0)
        return std::unexpected { StopProbeError {
            .kind = StopProbeErrorKind::NotStarted,
            .detail =
                std::format("cannot make {}: {}", path.string(), std::generic_category().message(errno)) } };
    return {};
}

} // namespace isoline::fuzz::testing
