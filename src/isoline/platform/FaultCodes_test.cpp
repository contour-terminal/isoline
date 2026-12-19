// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <ranges>

#include <isoline/platform/FaultCodes.hpp>
#include <isoline/platform/FaultContext.hpp>
#include <isoline/platform/Platform.hpp>

using isoline::platform::FaultCodeTable;
using isoline::platform::FaultKind;
using isoline::platform::faultKindOf;
using isoline::platform::FaultOrigin;
using isoline::platform::faultOriginOf;
using isoline::platform::faultSignalsOf;
using isoline::platform::OperatingSystem;
using isoline::platform::ResetHandReadback;

namespace
{

// Each system's numbers, spelled out as the test's own oracle.
constexpr auto Segv = 11;
constexpr auto LinuxBus = 7;
constexpr auto BsdBus = 10;
constexpr auto MapError = 1;
constexpr auto AccessError = 2;
constexpr auto BusAlignmentError = 1;
constexpr auto BusAddressError = 2;
constexpr auto BusObjectError = 3;
constexpr auto FreeBsdCompatibilityPageFault = 12; ///< UCODE_PAGEFLT, sys/vm/vm_fault.c.
constexpr auto LinuxBusMachineCheck = 4;           ///< BUS_MCEERR_AR: a hardware memory error.
constexpr auto AccessViolation = static_cast<int>(0xC000'0005U);
constexpr auto InPageError = static_cast<int>(0xC000'0006U);

/// One si_code of one system, and who it says raised the signal.
struct OriginRow
{
    OperatingSystem system; ///< The system.
    int code;               ///< Its si_code.
    FaultOrigin origin;     ///< Who raised it.
};

/// Each system's own codes (Linux include/uapi/asm-generic/siginfo.h; xnu bsd/sys/signal.h; FreeBSD
/// sys/sys/signal.h): its sent ones, its fault codes, and the codes next to its sent range.
constexpr auto OriginRows = std::to_array<OriginRow>({
    { OperatingSystem::Linux, 0, FaultOrigin::Sent },   // SI_USER
    { OperatingSystem::Linux, -1, FaultOrigin::Sent },  // SI_QUEUE
    { OperatingSystem::Linux, -6, FaultOrigin::Sent },  // SI_TKILL
    { OperatingSystem::Linux, -60, FaultOrigin::Sent }, // SI_ASYNCNL
    { OperatingSystem::Linux, MapError, FaultOrigin::Kernel },
    { OperatingSystem::Linux, AccessError, FaultOrigin::Kernel },
    { OperatingSystem::Linux, 0x80, FaultOrigin::Kernel },    // SI_KERNEL: a general-protection fault
    { OperatingSystem::Linux, 0x10001, FaultOrigin::Kernel }, // BSD's SI_USER means nothing here
    { OperatingSystem::MacOS, 0x10001, FaultOrigin::Sent },   // SI_USER
    { OperatingSystem::MacOS, 0x10002, FaultOrigin::Sent },   // SI_QUEUE
    { OperatingSystem::MacOS, 0x10005, FaultOrigin::Sent },   // SI_MESGQ
    { OperatingSystem::MacOS, 0x10006, FaultOrigin::Kernel }, // past its last
    { OperatingSystem::MacOS, 0, FaultOrigin::Kernel },       // x86-64's general-protection fault
    { OperatingSystem::MacOS, -6, FaultOrigin::Kernel },      // Linux's SI_TKILL means nothing here
    { OperatingSystem::MacOS, MapError, FaultOrigin::Kernel },
    { OperatingSystem::MacOS, AccessError, FaultOrigin::Kernel },
    { OperatingSystem::FreeBSD, 0, FaultOrigin::Sent },       // SI_NOINFO
    { OperatingSystem::FreeBSD, 0x10001, FaultOrigin::Sent }, // SI_USER
    { OperatingSystem::FreeBSD, 0x10002, FaultOrigin::Sent }, // SI_QUEUE
    { OperatingSystem::FreeBSD, 0x10006, FaultOrigin::Sent }, // SI_KERNEL: kern_psignal, posted
    { OperatingSystem::FreeBSD, 0x10007, FaultOrigin::Sent }, // SI_LWP: thr_kill, pthread_kill
    { OperatingSystem::FreeBSD, 0x10008, FaultOrigin::Kernel },
    { OperatingSystem::FreeBSD, -6, FaultOrigin::Kernel },
    { OperatingSystem::FreeBSD, MapError, FaultOrigin::Kernel },
    { OperatingSystem::FreeBSD, AccessError, FaultOrigin::Kernel },
    { OperatingSystem::FreeBSD, FreeBsdCompatibilityPageFault, FaultOrigin::Kernel },
    { OperatingSystem::Windows, 0, FaultOrigin::Kernel },
    { OperatingSystem::Windows, -6, FaultOrigin::Kernel },
    { OperatingSystem::Windows, 0x10001, FaultOrigin::Kernel },
});

} // namespace

TEST_CASE("FaultCodes.faultCodeTable")
{
    // One row per (system, signal, code).
    for (auto const index: std::views::iota(std::size_t { 0 }, FaultCodeTable.size()))
        for (auto const other: std::views::iota(index + 1, FaultCodeTable.size()))
            CHECK_FALSE((FaultCodeTable[index].system == FaultCodeTable[other].system
                         && FaultCodeTable[index].signal == FaultCodeTable[other].signal
                         && FaultCodeTable[index].code == FaultCodeTable[other].code));
    for (auto const system: { OperatingSystem::Linux, OperatingSystem::MacOS, OperatingSystem::FreeBSD })
    {
        INFO("system " << static_cast<int>(system));
        CHECK(faultKindOf(system, Segv, MapError) == FaultKind::AccessViolation);
        CHECK(faultKindOf(system, Segv, AccessError) == FaultKind::AccessViolation);
        CHECK(faultKindOf(system, Segv, 3) == FaultKind::Other);
        CHECK(faultSignalsOf(system).intercepted().front() == Segv);
    }
    // Linux intercepts no SIGBUS, and none of its codes is a fault: a machine check stays a crash.
    CHECK(faultSignalsOf(OperatingSystem::Linux).intercepted().size() == 1);
    CHECK(std::ranges::none_of(FaultCodeTable, [](auto const& row) {
        return row.system == OperatingSystem::Linux && row.signal != Segv;
    }));
    CHECK(faultKindOf(OperatingSystem::Linux, LinuxBus, BusAddressError) == FaultKind::Other);
    CHECK(faultKindOf(OperatingSystem::Linux, LinuxBus, LinuxBusMachineCheck) == FaultKind::Other);
    // macOS and FreeBSD intercept SIGBUS. macOS's code is its architecture's (arm64 BUS_ADRALN, x86-64
    // BUS_ADRERR); FreeBSD's is its compatibility page fault, its BUS_ADRERR (a segment fault) no guard hit.
    for (auto const system: { OperatingSystem::MacOS, OperatingSystem::FreeBSD })
    {
        CHECK(faultSignalsOf(system).intercepted().size() == 2);
        CHECK(faultSignalsOf(system).intercepted().back() == BsdBus);
        CHECK(faultKindOf(system, BsdBus, BusObjectError) == FaultKind::Other);
    }
    CHECK(faultKindOf(OperatingSystem::MacOS, BsdBus, BusAlignmentError) == FaultKind::BusError);
    CHECK(faultKindOf(OperatingSystem::MacOS, BsdBus, BusAddressError) == FaultKind::BusError);
    CHECK(faultKindOf(OperatingSystem::MacOS, BsdBus, FreeBsdCompatibilityPageFault) == FaultKind::Other);
    CHECK(faultKindOf(OperatingSystem::FreeBSD, BsdBus, FreeBsdCompatibilityPageFault)
          == FaultKind::BusError);
    CHECK(faultKindOf(OperatingSystem::FreeBSD, BsdBus, BusAddressError) == FaultKind::Other);
    CHECK(faultKindOf(OperatingSystem::FreeBSD, BsdBus, BusAlignmentError) == FaultKind::Other);
    // xnu reads no SA_RESETHAND back (bsd/kern/kern_sig.c); Linux and FreeBSD do.
    CHECK(faultSignalsOf(OperatingSystem::MacOS).resetHandReadback == ResetHandReadback::Hidden);
    CHECK(faultSignalsOf(OperatingSystem::Linux).resetHandReadback == ResetHandReadback::Reported);
    CHECK(faultSignalsOf(OperatingSystem::FreeBSD).resetHandReadback == ResetHandReadback::Reported);
    // Windows: reads and writes are access violations; an execute violation (DEP) is Other, and an in-page
    // error is no fault of Isoline's; every exception is the kernel's.
    CHECK(faultSignalsOf(OperatingSystem::Windows).intercepted().empty());
    CHECK(faultKindOf(OperatingSystem::Windows, AccessViolation, 0) == FaultKind::AccessViolation);
    CHECK(faultKindOf(OperatingSystem::Windows, AccessViolation, 1) == FaultKind::AccessViolation);
    CHECK(faultKindOf(OperatingSystem::Windows, AccessViolation, 8) == FaultKind::Other);
    CHECK(faultKindOf(OperatingSystem::Windows, InPageError, 0) == FaultKind::Other);
}

TEST_CASE("FaultCodes.sentCodeTable")
{
    // Who raised a signal, by each system's own si_code numbers: SI_USER is 0 on Linux and 0x10001 on macOS
    // and FreeBSD, whose 0 is a kernel fault (macOS) or no information (FreeBSD).
    for (auto const& row: OriginRows)
    {
        INFO("system " << static_cast<int>(row.system) << ", si_code " << row.code);
        CHECK(faultOriginOf(row.system, row.code) == row.origin);
    }
    // No fault code of any system is a sent one.
    for (auto const& row: FaultCodeTable)
        CHECK(faultOriginOf(row.system, row.code) == FaultOrigin::Kernel);
}
