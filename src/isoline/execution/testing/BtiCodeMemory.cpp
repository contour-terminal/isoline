// SPDX-License-Identifier: Apache-2.0
// BtiCodeMemory on arm64 Linux: anonymous pages from mmap, made coherent for instruction fetch, sealed by
// mprotect with PROT_BTI where the kernel reports HWCAP2_BTI; and the helper process, by posix_spawn.

#include <isoline/execution/testing/BtiCodeMemory.hpp>

#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/wait.h>

#include <array>
#include <cstddef>
#include <cstring>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <spawn.h>
#include <unistd.h>

#include <isoline/execution/CpuFeatureProbe.hpp>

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

      private:
        void* _base;
        std::size_t _mappedBytes;
        std::size_t _codeBytes;
    };
} // namespace

BranchTargetEnforcement branchTargetEnforcement() noexcept
{
    auto const word = readHardwareCapabilityWord(HardwareCapabilityWord::Hwcap2).value_or(0);
    return (word & HWCAP2_BTI) != 0 ? BranchTargetEnforcement::Enforced
                                    : BranchTargetEnforcement::Unavailable;
}

std::expected<std::unique_ptr<ISealedCode>, CodeMemoryError> BtiCodeMemory::seal(
    std::span<std::byte const> bytes)
{
    if (branchTargetEnforcement() == BranchTargetEnforcement::Unavailable)
        return std::unexpected { CodeMemoryError::ProtectRefused };
    auto const pageBytes = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
    auto const mappedBytes = mappedBytesOf(bytes.size(), pageBytes);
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

std::optional<ProcessEnd> runBtiDeathHelper(std::string_view path, BtiHelperProgram program)
{
    if (branchTargetEnforcement() == BranchTargetEnforcement::Unavailable)
        return std::nullopt;
    auto executable = std::string { path };
    auto argument = std::string { argumentOf(program) };
    auto const arguments = std::to_array<char*>({ executable.data(), argument.data(), nullptr });
    auto child = pid_t { 0 };
    if (::posix_spawn(&child, executable.c_str(), nullptr, nullptr, arguments.data(), environ) != 0)
        return std::nullopt;
    auto status = 0;
    if (::waitpid(child, &status, 0) != child)
        return std::nullopt;
    if (WIFSIGNALED(status))
        return ProcessEnd { .ending = ProcessEnding::Signaled, .code = WTERMSIG(status) };
    return ProcessEnd { .ending = ProcessEnding::Exited, .code = WEXITSTATUS(status) };
}

} // namespace isoline::execution::testing
