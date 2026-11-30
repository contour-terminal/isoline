// SPDX-License-Identifier: Apache-2.0
#pragma once

// Code memory whose pages ask the CPU to enforce branch targets (BTI), for the arm64 hardening tests (P6 Task
// 12), and the helper process that proves the enforcement bites. A test double, linked into no shipped
// binary: P7's code memory takes its place with the ArmBti seal row (P6 Task 16). The platform's half is
// CMake-selected: BtiCodeMemory.cpp on arm64 Linux, which seals by mprotect(PROT_READ | PROT_EXEC | PROT_BTI)
// and spawns the helper; BtiCodeMemoryNone.cpp everywhere else, where nothing is enforced.

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

#include <isoline/execution/CodeMemory.hpp>

namespace isoline::execution::testing
{

/// Whether the running system enforces BTI on pages that ask for it.
enum class BranchTargetEnforcement : uint8_t
{
    Unavailable, ///< It does not: another system, or an arm64 CPU or kernel without BTI (HWCAP2_BTI unset).
    Enforced,    ///< It does: an indirect branch to anything but a landing pad of its kind faults.
};

/// The running system's BTI enforcement.
[[nodiscard]] BranchTargetEnforcement branchTargetEnforcement() noexcept;

/// Code memory that maps the code read-write, copies it, makes it coherent for instruction fetch, and seals
/// it read-execute with PROT_BTI, so that every indirect branch into it must land on a pad. Where enforcement
/// is unavailable, every seal is refused (ProtectRefused). Stateless.
class BtiCodeMemory final: public ICodeMemory
{
  public:
    [[nodiscard]] std::expected<std::unique_ptr<ISealedCode>, CodeMemoryError> seal(
        std::span<std::byte const> bytes) override;
};

/// What the helper runs: its br_table program with its pads, or with every jump-table pad stripped.
enum class BtiHelperProgram : uint8_t
{
    Padded,  ///< As compiled: it must run, and the helper exits 0.
    Padless, ///< Every bti j replaced by a nop before the seal: the br into it must fault.
};

/// How a helper process ended.
enum class ProcessEnding : uint8_t
{
    Exited,   ///< It exited, with a status.
    Signaled, ///< A signal ended it.
};

/// A helper process's end.
struct ProcessEnd
{
    ProcessEnding ending = ProcessEnding::Exited; ///< How.
    int code = 0;                                 ///< Its exit status, or the signal's number.
};

/// The helper's argument that selects @p program.
[[nodiscard]] constexpr std::string_view argumentOf(BtiHelperProgram program) noexcept
{
    return program == BtiHelperProgram::Padded ? std::string_view { "padded" }
                                               : std::string_view { "padless" };
}

/// Runs the BTI death helper (BtiDeathHelper.cpp) at @p path on @p program in a process of its own and waits
/// for it.
/// @param path The helper executable; CMake's ISOLINE_BTI_DEATH_HELPER.
/// @return How it ended; none where enforcement is unavailable or the process could not be started.
[[nodiscard]] std::optional<ProcessEnd> runBtiDeathHelper(std::string_view path, BtiHelperProgram program);

} // namespace isoline::execution::testing
