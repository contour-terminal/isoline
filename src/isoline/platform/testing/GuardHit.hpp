// SPDX-License-Identifier: Apache-2.0
#pragma once

// How each platform reports what the guard-page tests do, as the tests' own oracle: a load from a reserved,
// inaccessible page (a guard hit), and a SIGSEGV a thread sends itself. The numbers are each system's own,
// spelled out so that every row reads the same on every host, and taken from what each system's kernel
// raises (Linux arch/*/mm/fault.c; xnu bsd/uxkern/ux_exception.c and bsd/dev/*/unix_signal.c; FreeBSD
// sys/vm/vm_fault.c), each checked by its CI job.

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

#include <isoline/platform/FaultContext.hpp>
#include <isoline/platform/Platform.hpp>

namespace isoline::platform::testing
{

/// One (signal, code) a guard hit may reach the handler with, and the kind FaultCodeTable must give it.
struct GuardHitOutcome
{
    int signal = 0;                    ///< The signal; Windows: the exception code.
    int code = 0;                      ///< si_code; Windows: ExceptionInformation[0].
    FaultKind kind = FaultKind::Other; ///< What FaultCodeTable makes of it.
};

/// How one (system, architecture) reports a guard hit and a sent SIGSEGV.
struct GuardHitRow
{
    OperatingSystem system = OperatingSystem::Linux; ///< The system.
    Architecture architecture = Architecture::X64;   ///< The architecture.
    std::array<GuardHitOutcome, 2> outcomes {};      ///< The guard hit's outcomes, the first outcomeCount.
    uint8_t outcomeCount = 0;                        ///< How many the system may report.
    FaultOrigin sentOrigin = FaultOrigin::Sent;      ///< The origin a SIGSEGV the thread sends itself gets.

    /// The outcomes.
    [[nodiscard]] constexpr std::span<GuardHitOutcome const> possible() const noexcept
    {
        return std::span { outcomes }.first(outcomeCount);
    }
};

namespace detail
{
    inline constexpr auto Segv = 11;
    inline constexpr auto BsdBus = 10;
    inline constexpr auto AccessError = 2;             ///< SEGV_ACCERR.
    inline constexpr auto BusAlignmentError = 1;       ///< BUS_ADRALN.
    inline constexpr auto BusAddressError = 2;         ///< BUS_ADRERR.
    inline constexpr auto CompatibilityPageFault = 12; ///< FreeBSD's UCODE_PAGEFLT.
    inline constexpr auto AccessViolation = static_cast<int>(0xC000'0005U);
    inline constexpr auto Read = 0;

    inline constexpr auto LinuxHit = GuardHitOutcome { Segv, AccessError, FaultKind::AccessViolation };
    inline constexpr auto WindowsHit = GuardHitOutcome { AccessViolation, Read, FaultKind::AccessViolation };
} // namespace detail

/// Every (system, architecture). Linux raises SIGSEGV's SEGV_ACCERR for a PROT_NONE page. macOS raises SIGBUS
/// for a mapped PROT_NONE page (KERN_PROTECTION_FAILURE), with the code xnu fills in for SIGBUS by
/// architecture, and fills SIGSEGV's code in whoever sent it, so a sent SIGSEGV is the kernel's there.
/// FreeBSD raises SIGSEGV's SEGV_ACCERR, or SIGBUS with UCODE_PAGEFLT under machdep.prot_fault_translation=1
/// (its CI job runs both). Windows raises a read access violation.
inline constexpr auto GuardHitTable = std::to_array<GuardHitRow>({
    { OperatingSystem::Linux, Architecture::X64, { detail::LinuxHit }, 1, FaultOrigin::Sent },
    { OperatingSystem::Linux, Architecture::Arm64, { detail::LinuxHit }, 1, FaultOrigin::Sent },
    { OperatingSystem::MacOS,
      Architecture::X64,
      { GuardHitOutcome { detail::BsdBus, detail::BusAddressError, FaultKind::BusError } },
      1,
      FaultOrigin::Kernel },
    { OperatingSystem::MacOS,
      Architecture::Arm64,
      { GuardHitOutcome { detail::BsdBus, detail::BusAlignmentError, FaultKind::BusError } },
      1,
      FaultOrigin::Kernel },
    { OperatingSystem::FreeBSD,
      Architecture::X64,
      { GuardHitOutcome { detail::Segv, detail::AccessError, FaultKind::AccessViolation },
        GuardHitOutcome { detail::BsdBus, detail::CompatibilityPageFault, FaultKind::BusError } },
      2,
      FaultOrigin::Sent },
    { OperatingSystem::FreeBSD,
      Architecture::Arm64,
      { GuardHitOutcome { detail::Segv, detail::AccessError, FaultKind::AccessViolation },
        GuardHitOutcome { detail::BsdBus, detail::CompatibilityPageFault, FaultKind::BusError } },
      2,
      FaultOrigin::Sent },
    { OperatingSystem::Windows, Architecture::X64, { detail::WindowsHit }, 1, FaultOrigin::Kernel },
    { OperatingSystem::Windows, Architecture::Arm64, { detail::WindowsHit }, 1, FaultOrigin::Kernel },
});

/// @p system's and @p architecture's row; Linux x86-64's for a pair without one (an architecture without
/// a backend runs no guard-page test).
[[nodiscard]] constexpr GuardHitRow const& guardHitOf(OperatingSystem system,
                                                      Architecture architecture) noexcept
{
    auto const row = std::ranges::find_if(GuardHitTable, [&](GuardHitRow const& candidate) {
        return candidate.system == system && candidate.architecture == architecture;
    });
    return row != GuardHitTable.end() ? *row : GuardHitTable.front();
}

/// Whether @p row lists the kind @p kind among its outcomes.
[[nodiscard]] constexpr bool listsKind(GuardHitRow const& row, FaultKind kind) noexcept
{
    return std::ranges::any_of(row.possible(),
                               [kind](GuardHitOutcome const& outcome) { return outcome.kind == kind; });
}

} // namespace isoline::platform::testing
