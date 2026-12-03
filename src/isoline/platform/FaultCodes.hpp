// SPDX-License-Identifier: Apache-2.0
#pragma once

// Which signals and exception codes are faults Isoline's handler looks at, per operating system, as data.
// The values are each system's own numbers, spelled out so that every row is testable on every host; the
// platform's interception file checks its own system's rows against its headers at compile time
// (FaultInterceptionPosix.cpp, FaultInterceptionWindows.cpp).
//
// Linux intercepts SIGSEGV alone: it never raises SIGBUS for PROT_NONE, and its SIGBUS also reports hardware
// memory errors (BUS_MCEERR_AR) and truncated shared mappings, which must never become a guest's trap. macOS
// raises SIGBUS for an access to a mapped PROT_NONE page, so it takes SIGBUS too; xnu synthesizes SIGBUS's
// code by architecture (arm64 BUS_ADRALN, x86-64 BUS_ADRERR, bsd/dev/*/unix_signal.c), whatever the cause.
// FreeBSD raises SIGSEGV's SEGV_ACCERR for a protection fault, except in its compatibility translation
// (machdep.prot_fault_translation=1, or a binary older than its ABI note), which raises SIGBUS with code 12
// (UCODE_PAGEFLT, sys/vm/vm_fault.c), so it takes that SIGBUS. Windows intercepts
// EXCEPTION_ACCESS_VIOLATION reads and writes; an execute violation (DEP, 8) is Other, and
// EXCEPTION_IN_PAGE_ERROR (a paging I/O error) is no row at all.
//
// Who raised a signal is SentCodeTable's: the si_code ranges each system marks a sent signal with (Linux
// SI_USER 0 and every negative code; macOS and FreeBSD SI_USER 0x10001 and its neighbours).

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>

#include <isoline/platform/FaultContext.hpp>
#include <isoline/platform/Platform.hpp>

namespace isoline::platform
{

/// Whether reading a disposition back with sigaction reports its SA_RESETHAND.
enum class ResetHandReadback : uint8_t
{
    /// Left out of the flags read back (xnu's sigaction, bsd/kern/kern_sig.c, reports no SA_RESETHAND): a
    /// SA_RESETHAND handler Isoline replaces is chained to as a lasting one, called on every fault it does
    /// not end, and uninstall restores it without the flag. Known limitation of macOS: a crash
    /// reporter there restores SIG_DFL itself before it returns.
    Hidden,
    Reported, ///< Reported: chaining calls the handler once, then treats the signal as SIG_DFL's.
};

/// The signals one operating system's handler takes, and the sigaction flags it installs with.
struct FaultSignalRow
{
    OperatingSystem system = OperatingSystem::Linux; ///< The system; equal to the row's index.
    std::array<int, 2> signals {};                   ///< The signals, the first signalCount of them.
    uint8_t signalCount = 0;                         ///< How many; 0 where faults are no signals (Windows).
    /// SA_SIGINFO | SA_ONSTACK | SA_NODEFER: the handler gets the context, runs on the thread's alternate
    /// stack, and a previous handler it chains to may leave by longjmp without leaving the signal blocked.
    int actionFlags = 0;
    ResetHandReadback resetHandReadback = ResetHandReadback::Hidden; ///< What a SA_RESETHAND reads back as.

    /// The signals.
    [[nodiscard]] constexpr std::span<int const> intercepted() const noexcept
    {
        return std::span { signals }.first(signalCount);
    }
};

namespace detail
{
    // Each system's own numbers (signal.h, winnt.h).
    inline constexpr auto LinuxSegv = 11;
    inline constexpr auto BsdSegv = 11;
    inline constexpr auto BsdBus = 10;
    inline constexpr auto SegvMapError = 1;      ///< SEGV_MAPERR, the same on all three.
    inline constexpr auto SegvAccessError = 2;   ///< SEGV_ACCERR, the same on all three.
    inline constexpr auto BusAlignmentError = 1; ///< BUS_ADRALN, the same on all three.
    inline constexpr auto BusAddressError = 2;   ///< BUS_ADRERR, the same on all three.
    /// FreeBSD's UCODE_PAGEFLT (T_PAGEFLT on x86): SIGBUS's code in its protection-fault compatibility path.
    inline constexpr auto FreeBsdCompatibilityPageFault = 12;
    inline constexpr auto LinuxSentLowest = std::numeric_limits<int>::min(); ///< Below SI_ASYNCNL (−60).
    inline constexpr auto LinuxUser = 0;                                     ///< SI_USER.
    inline constexpr auto BsdUser = 0x10001;                                 ///< SI_USER.
    inline constexpr auto MacMessageQueue = 0x10005;                         ///< SI_MESGQ, macOS's last.
    inline constexpr auto FreeBsdNoInformation = 0;                          ///< SI_NOINFO.
    inline constexpr auto FreeBsdLightweightProcess = 0x10007;               ///< SI_LWP (thr_kill), its last.
    inline constexpr auto LinuxFlags =
        0x0000'0004 | 0x0800'0000 | 0x4000'0000;               ///< SA_SIGINFO|SA_ONSTACK|SA_NODEFER.
    inline constexpr auto BsdFlags = 0x0040 | 0x0001 | 0x0010; ///< SA_SIGINFO|SA_ONSTACK|SA_NODEFER.
    /// EXCEPTION_ACCESS_VIOLATION, as the int the table holds.
    inline constexpr auto WindowsAccessViolation = static_cast<int>(0xC000'0005U);
    inline constexpr auto WindowsRead = 0;  ///< ExceptionInformation[0] of a read.
    inline constexpr auto WindowsWrite = 1; ///< ExceptionInformation[0] of a write.
} // namespace detail

/// Every operating system's signals, at its enumerator's index.
inline constexpr auto FaultSignalTable = std::to_array<FaultSignalRow>({
    { .system = OperatingSystem::Linux,
      .signals = { detail::LinuxSegv, 0 },
      .signalCount = 1,
      .actionFlags = detail::LinuxFlags,
      .resetHandReadback = ResetHandReadback::Reported },
    { .system = OperatingSystem::MacOS,
      .signals = { detail::BsdSegv, detail::BsdBus },
      .signalCount = 2,
      .actionFlags = detail::BsdFlags,
      .resetHandReadback = ResetHandReadback::Hidden },
    { .system = OperatingSystem::FreeBSD,
      .signals = { detail::BsdSegv, detail::BsdBus },
      .signalCount = 2,
      .actionFlags = detail::BsdFlags,
      .resetHandReadback = ResetHandReadback::Reported },
    { .system = OperatingSystem::Windows, .signals = { 0, 0 }, .signalCount = 0, .actionFlags = 0 },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: FaultSignalTable)
            if (std::to_underlying(row.system) != index++ || row.signalCount > row.signals.size())
                return false;
        return index == OperatingSystemCount;
    }(),
    "FaultSignalTable holds one row per OperatingSystem, at its enumerator's index");

/// One (signal, code) a system reports a fault with, and what kind of fault it is. On Windows the signal is
/// the exception code and the code ExceptionInformation[0].
struct FaultCodeRow
{
    OperatingSystem system = OperatingSystem::Linux; ///< The system.
    int signal = 0;                                  ///< The signal, or Windows' exception code.
    int code = 0;                                    ///< si_code, or Windows' ExceptionInformation[0].
    FaultKind kind = FaultKind::Other;               ///< What it is.
};

/// Every (signal, code) of every system that is a fault the handler classifies; any other is Other.
inline constexpr auto FaultCodeTable = std::to_array<FaultCodeRow>({
    { OperatingSystem::Linux, detail::LinuxSegv, detail::SegvMapError, FaultKind::AccessViolation },
    { OperatingSystem::Linux, detail::LinuxSegv, detail::SegvAccessError, FaultKind::AccessViolation },
    { OperatingSystem::MacOS, detail::BsdSegv, detail::SegvMapError, FaultKind::AccessViolation },
    { OperatingSystem::MacOS, detail::BsdSegv, detail::SegvAccessError, FaultKind::AccessViolation },
    { OperatingSystem::MacOS, detail::BsdBus, detail::BusAlignmentError, FaultKind::BusError },
    { OperatingSystem::MacOS, detail::BsdBus, detail::BusAddressError, FaultKind::BusError },
    { OperatingSystem::FreeBSD, detail::BsdSegv, detail::SegvMapError, FaultKind::AccessViolation },
    { OperatingSystem::FreeBSD, detail::BsdSegv, detail::SegvAccessError, FaultKind::AccessViolation },
    { OperatingSystem::FreeBSD, detail::BsdBus, detail::FreeBsdCompatibilityPageFault, FaultKind::BusError },
    { OperatingSystem::Windows,
      detail::WindowsAccessViolation,
      detail::WindowsRead,
      FaultKind::AccessViolation },
    { OperatingSystem::Windows,
      detail::WindowsAccessViolation,
      detail::WindowsWrite,
      FaultKind::AccessViolation },
});

/// @p system's signal row.
[[nodiscard]] constexpr FaultSignalRow const& faultSignalsOf(OperatingSystem system) noexcept
{
    return FaultSignalTable[std::to_underlying(system)];
}

/// What kind of fault @p system reports with @p signal and @p code.
/// @param system The operating system.
/// @param signal The signal (Windows: the exception code).
/// @param code si_code (Windows: ExceptionInformation[0]).
/// @return The row's kind; Other for a pair no row names.
[[nodiscard]] constexpr FaultKind faultKindOf(OperatingSystem system, int signal, int code) noexcept
{
    for (auto const& row: FaultCodeTable)
        if (row.system == system && row.signal == signal && row.code == code)
            return row.kind;
    return FaultKind::Other;
}

/// One range of si_code values a system marks a sent signal with: one another process or thread raised (kill,
/// tgkill, thr_kill, sigqueue), or the kernel posted on someone's behalf, rather than the faulting
/// instruction.
struct SentCodeRow
{
    OperatingSystem system = OperatingSystem::Linux; ///< The system.
    int lowest = 0;                                  ///< The range's first code.
    int highest = 0;                                 ///< Its last.
};

/// Every system's sent codes, each its own numbers (signal.h).
inline constexpr auto SentCodeTable = std::to_array<SentCodeRow>({
    // SI_USER 0, SI_QUEUE −1, SI_TIMER −2, SI_MESGQ −3, SI_ASYNCIO −4, SI_SIGIO −5, SI_TKILL −6,
    // SI_DETHREAD −7, SI_ASYNCNL −60. SI_KERNEL (0x80) stays the kernel's: Linux raises SIGSEGV with it for a
    // fault of the instruction (a general-protection fault).
    { .system = OperatingSystem::Linux, .lowest = detail::LinuxSentLowest, .highest = detail::LinuxUser },
    // SI_USER 0x10001, SI_QUEUE, SI_TIMER, SI_ASYNCIO, SI_MESGQ 0x10005. A code of 0 is the kernel's: x86-64
    // raises SIGSEGV with it for a general-protection fault. xnu also fills SIGSEGV's and SIGBUS's code in by
    // signal, not by sender (bsd/dev/*/unix_signal.c), so a kill(SIGSEGV) reaches the handler with a fault's
    // code: on macOS only the address and the program counter tell it from a guest's fault.
    { .system = OperatingSystem::MacOS, .lowest = detail::BsdUser, .highest = detail::MacMessageQueue },
    // SI_NOINFO 0; SI_USER 0x10001 … SI_MESGQ, SI_KERNEL 0x10006 (kern_psignal: posted, never the
    // instruction's), SI_LWP 0x10007.
    { .system = OperatingSystem::FreeBSD,
      .lowest = detail::FreeBsdNoInformation,
      .highest = detail::FreeBsdNoInformation },
    { .system = OperatingSystem::FreeBSD,
      .lowest = detail::BsdUser,
      .highest = detail::FreeBsdLightweightProcess },
});

/// Who raised a fault @p system reports with si_code @p code: a code of the system's SentCodeTable is a
/// signal someone sent, whose si_addr aliases si_pid and si_uid; any other is the kernel's, for the faulting
/// instruction. Every Windows exception is the kernel's.
[[nodiscard]] constexpr FaultOrigin faultOriginOf(OperatingSystem system, int code) noexcept
{
    for (auto const& row: SentCodeTable)
        if (row.system == system && row.lowest <= code && code <= row.highest)
            return FaultOrigin::Sent;
    return FaultOrigin::Kernel;
}

} // namespace isoline::platform
