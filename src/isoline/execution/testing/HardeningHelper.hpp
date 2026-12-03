// SPDX-License-Identifier: Apache-2.0
#pragma once

// The hardening helper of the arm64 hardening tests (P6 Task 12): the process that proves BTI enforcement
// bites and that PAC authentication runs, its programs, and how a test runs it. Its code is sealed by the
// system's code memory, which seals with PROT_BTI where the platform row, the code's landing pads and the
// processor allow (execution::FinalProtectionTable). Test support, linked into no shipped binary. The
// runner is CMake-selected: HardeningHelperRunner.cpp on arm64 Linux, which spawns the helper by
// posix_spawn; HardeningHelperRunnerNone.cpp everywhere else, where no helper runs.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>

#include <isoline/platform/HardwareCapabilities.hpp>

namespace isoline::execution::testing
{

/// What the hardening helper (HardeningHelper.cpp) runs.
enum class HardeningHelperProgram : uint8_t
{
    Padded,  ///< Its br_table program as compiled, sealed with PROT_BTI: it must run, and the helper exits 0.
    Padless, ///< The same with every bti j replaced by a nop before the seal: the br into it must fault.
    MisSigned, ///< Its br_table program with every paciasp replaced by paciaz, sealed without PROT_BTI: each
               ///< frame signs its return address against 0, not sp, so that autiasp fails where PAC runs
               ///< and the helper dies; where PAC does not (every hint a NOP), it runs and exits 0.
    Stalled,   ///< No program: the helper sleeps until it is killed, the deadline's own check.
};

/// What a helper program asks of the system before it means anything.
enum class HelperRequirement : uint8_t
{
    None,                 ///< Nothing: it runs on any arm64 Linux.
    BranchTargetEnforced, ///< BTI: platform::IHardwareCapabilities::branchTargetIdentification() Supported.
};

/// One helper program: its argument on the helper's command line, and what it requires.
struct HardeningHelperRow
{
    HardeningHelperProgram program; ///< The program.
    std::string_view argument;      ///< Its argument.
    HelperRequirement requirement;  ///< What it requires.
};

/// Every helper program, in HardeningHelperProgram's order.
inline constexpr auto HardeningHelperTable = std::to_array<HardeningHelperRow>({
    { .program = HardeningHelperProgram::Padded,
      .argument = "padded",
      .requirement = HelperRequirement::BranchTargetEnforced },
    { .program = HardeningHelperProgram::Padless,
      .argument = "padless",
      .requirement = HelperRequirement::BranchTargetEnforced },
    { .program = HardeningHelperProgram::MisSigned,
      .argument = "mis-signed",
      .requirement = HelperRequirement::None },
    { .program = HardeningHelperProgram::Stalled,
      .argument = "stalled",
      .requirement = HelperRequirement::None },
});

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, HardeningHelperTable.size()))
            if (std::to_underlying(HardeningHelperTable[index].program) != index)
                return false;
        return true;
    }(),
    "HardeningHelperTable must hold one row per HardeningHelperProgram, in its order");

/// The row of @p program.
[[nodiscard]] constexpr HardeningHelperRow const& helperRowOf(HardeningHelperProgram program) noexcept
{
    return HardeningHelperTable[std::to_underlying(program)];
}

/// How a helper process ended.
enum class ProcessEnding : uint8_t
{
    Exited,   ///< It exited, with a status.
    Signaled, ///< A signal ended it.
    TimedOut, ///< It outlived its deadline and was killed (SIGKILL).
};

/// A helper process's end.
struct ProcessEnd
{
    ProcessEnding ending = ProcessEnding::Exited; ///< How.
    int code = 0;                                 ///< Its exit status, or the signal's number; 0 timed out.
};

/// Runs the hardening helper at @p path on @p program in a process of its own and waits for it, at most
/// @p deadline: past it the process is killed.
/// @param path The helper executable; CMake's ISOLINE_HARDENING_HELPER.
/// @param program What it runs.
/// @param deadline How long it may run.
/// @param hardware The processor's capabilities, which decide @p program's requirement.
/// @return How it ended; none where @p program's requirement does not hold, where no helper is built (every
///         system but arm64 Linux), or where the process could not be started or waited for.
[[nodiscard]] std::optional<ProcessEnd> runHardeningHelper(std::string_view path,
                                                           HardeningHelperProgram program,
                                                           std::chrono::milliseconds deadline,
                                                           platform::IHardwareCapabilities const& hardware);

} // namespace isoline::execution::testing
