// SPDX-License-Identifier: Apache-2.0
// BtiCodeMemory on arm64 Linux: anonymous pages from mmap, made coherent for instruction fetch, sealed by
// mprotect with PROT_BTI where the kernel reports HWCAP2_BTI; and the hardening helper process, by
// posix_spawn, waited for until its deadline.

#include <isoline/execution/testing/BtiCodeMemory.hpp>

#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/wait.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstring>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <spawn.h>
#include <unistd.h>

#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/PlatformCodeMemory.hpp>

namespace isoline::execution::testing
{

namespace
{
    /// Pages sealed read-execute with PROT_BTI, unmapped when destroyed.
    class BtiPages final: public ISealedCode
    {
      public:
        BtiPages(void* base, std::size_t mappedBytes, std::size_t codeBytes) noexcept:
            _base { base }, _mappedBytes { mappedBytes }, _codeBytes { codeBytes }
        {
        }

        BtiPages(BtiPages const&) = delete;
        BtiPages(BtiPages&&) = delete;
        BtiPages& operator=(BtiPages const&) = delete;
        BtiPages& operator=(BtiPages&&) = delete;

        ~BtiPages() override { ::munmap(_base, _mappedBytes); }

        [[nodiscard]] std::span<std::byte const> code() const noexcept override
        {
            return { static_cast<std::byte const*>(_base), _codeBytes };
        }

        [[nodiscard]] BranchTargetState branchTargets() const noexcept override
        {
            return BranchTargetState::Enforced;
        }

        // The seal cleared the data cache to the point of unification; a thread discards what it fetched.
        void synchronizeThisThread() const noexcept override { asm volatile("isb" ::: "memory"); }

      private:
        void* _base;
        std::size_t _mappedBytes;
        std::size_t _codeBytes;
    };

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

BtiEnforcement btiEnforcement() noexcept
{
    auto const word = readHardwareCapabilityWord(HardwareCapabilityWord::Hwcap2).value_or(0);
    return (word & HWCAP2_BTI) != 0 ? BtiEnforcement::Enforced : BtiEnforcement::Unavailable;
}

std::expected<std::unique_ptr<ISealedCode>, CodeMemoryError> BtiCodeMemory::seal(SealRequest const& request)
{
    auto const bytes = request.code;
    if (btiEnforcement() == BtiEnforcement::Unavailable)
        return std::unexpected { CodeMemoryError::ProtectRefused };
    auto const pageBytes = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
    auto const mappedBytes = static_cast<std::size_t>(mappedBytesOf(bytes.size(), pageBytes));
    auto* const base =
        ::mmap(nullptr, mappedBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED)
        return std::unexpected { CodeMemoryError::MapRefused };
    if (!bytes.empty())
        std::memcpy(base, bytes.data(), bytes.size());
    auto* const begin = static_cast<char*>(base);
    __builtin___clear_cache(begin, begin + bytes.size());
    // Owned before it is sealed, so that a refusal unmaps it too.
    auto sealed = std::make_unique<BtiPages>(base, mappedBytes, bytes.size());
    if (::mprotect(base, mappedBytes, PROT_READ | PROT_EXEC | PROT_BTI) != 0)
        return std::unexpected { CodeMemoryError::ProtectRefused };
    return sealed;
}

std::optional<ProcessEnd> runHardeningHelper(std::string_view path,
                                             HardeningHelperProgram program,
                                             std::chrono::milliseconds deadline)
{
    auto const& row = helperRowOf(program);
    if (row.requirement == HelperRequirement::BranchTargetEnforced
        && btiEnforcement() == BtiEnforcement::Unavailable)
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
