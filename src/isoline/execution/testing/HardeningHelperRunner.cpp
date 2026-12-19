// SPDX-License-Identifier: Apache-2.0
// The hardening helper's runner on arm64 Linux: the helper process, by posix_spawn, waited for until its
// deadline.

#include <sys/wait.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <spawn.h>
#include <unistd.h>

#include <isoline/execution/testing/HardeningHelper.hpp>

namespace isoline::execution::testing
{

namespace
{
    /// What a sanitizer must leave to the kernel in the helper: its deaths by SIGSEGV, SIGBUS and SIGILL are
    /// the point, so AddressSanitizer reporting them and exiting would read as a helper that survived.
    constexpr auto HelperSanitizerOptions =
        std::string_view { "handle_segv=0:handle_sigbus=0:handle_sigill=0" };

    /// The environment the helper runs with: this process's, its ASAN_OPTIONS extended by
    /// HelperSanitizerOptions (later options win).
    [[nodiscard]] std::vector<std::string> helperEnvironmentOf(char const* const* environment)
    {
        constexpr auto AsanOptions = std::string_view { "ASAN_OPTIONS=" };
        auto entries = std::vector<std::string> {};
        auto options = std::string { AsanOptions };
        auto const isSet = [environment](std::size_t index) {
            return environment[index] != nullptr;
        };
        for (auto const index: std::views::iota(std::size_t { 0 }) | std::views::take_while(isSet))
        {
            auto const text = std::string_view { environment[index] };
            if (text.starts_with(AsanOptions))
                options.append(text.substr(AsanOptions.size())).append(":");
            else
                entries.emplace_back(text);
        }
        entries.push_back(options.append(HelperSanitizerOptions));
        return entries;
    }

    /// Waits for @p child as waitpid(@p flags) does, retried while a signal interrupts it.
    /// @return waitpid's result.
    [[nodiscard]] pid_t waitFor(pid_t child, int& status, int flags) noexcept
    {
        auto waited = ::waitpid(child, &status, flags);
        while (waited == -1 && errno == EINTR)
            waited = ::waitpid(child, &status, flags);
        return waited;
    }

    /// Kills @p child and reaps it, so that no helper outlives its runner. SIGKILL cannot be caught, so the
    /// child is gone whatever the wait reports; the wait only keeps it from lingering as a zombie.
    void killAndReap(pid_t child) noexcept
    {
        ::kill(child, SIGKILL);
        auto status = 0;
        static_cast<void>(waitFor(child, status, 0));
    }
} // namespace

std::optional<ProcessEnd> runHardeningHelper(std::string_view path,
                                             HardeningHelperProgram program,
                                             std::chrono::milliseconds deadline,
                                             platform::IHardwareCapabilities const& hardware)
{
    auto const& row = helperRowOf(program);
    if (row.requirement == HelperRequirement::BranchTargetEnforced
        && hardware.branchTargetIdentification() != platform::CapabilityState::Supported)
        return std::nullopt;
    auto executable = std::string { path };
    auto argument = std::string { row.argument };
    auto const arguments = std::to_array<char*>({ executable.data(), argument.data(), nullptr });
    auto environment = helperEnvironmentOf(environ);
    auto environmentPointers = std::vector<char*> {};
    for (auto& entry: environment)
        environmentPointers.push_back(entry.data());
    environmentPointers.push_back(nullptr);
    auto child = pid_t { 0 };
    if (::posix_spawn(
            &child, executable.c_str(), nullptr, nullptr, arguments.data(), environmentPointers.data())
        != 0)
        return std::nullopt;
    // Polled, so that a helper that never ends (a wild branch into a loop) fails its case instead of hanging
    // the suite: past the deadline it is killed and reaped. A wait that fails is not retried forever either:
    // the child is killed and reaped then too, never left running.
    constexpr auto PollInterval = std::chrono::milliseconds { 10 };
    auto const until = std::chrono::steady_clock::now() + deadline;
    auto status = 0;
    while (true)
    {
        auto const waited = waitFor(child, status, WNOHANG);
        if (waited == child)
            break;
        if (waited != 0)
        {
            killAndReap(child);
            return std::nullopt;
        }
        if (std::chrono::steady_clock::now() >= until)
        {
            killAndReap(child);
            return ProcessEnd { .ending = ProcessEnding::TimedOut, .code = 0 };
        }
        std::this_thread::sleep_for(PollInterval);
    }
    if (WIFSIGNALED(status))
        return ProcessEnd { .ending = ProcessEnding::Signaled, .code = WTERMSIG(status) };
    return ProcessEnd { .ending = ProcessEnding::Exited, .code = WEXITSTATUS(status) };
}

} // namespace isoline::execution::testing
