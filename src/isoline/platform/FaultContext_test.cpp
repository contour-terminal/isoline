// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <tuple>
#include <utility>

#include <isoline/platform/FaultContext.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/NativeFaultContext.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/testing/FakeFaultContext.hpp>
#include <isoline/platform/testing/FakeFaultInterception.hpp>
#include <isoline/platform/testing/GuardHit.hpp>
#include <isoline/platform/testing/SealedFaultingCode.hpp>

using isoline::platform::Architecture;
using isoline::platform::FaultKind;
using isoline::platform::FaultOrigin;
using isoline::platform::FaultVerdict;
using isoline::platform::IFaultContext;
using isoline::platform::InterceptionError;
using isoline::platform::InterceptionState;
using isoline::platform::systemFaultInterception;
using isoline::platform::ThisPlatform;

namespace
{

/// What a test's entry saw of a fault, in static storage: an entry is a plain function pointer.
struct Observation
{
    std::size_t faults = 0;                 ///< How many faults reached the entry.
    FaultKind kind = FaultKind::Other;      ///< The last one's kind.
    FaultOrigin origin = FaultOrigin::Sent; ///< Its origin.
    std::uintptr_t programCounter = 0;      ///< Its program counter.
    std::uintptr_t faultAddress = 0;        ///< Its address.
    std::uintptr_t addressRegister = 0;     ///< The address register's value.
    uint8_t addressRegisterNumber = 0;      ///< Which register that is.
    std::uintptr_t resumeAt = 0;            ///< Where the entry redirects.
};

Observation observed {};

/// What a test's entry read of PinnedEntry's pinned registers at its fault, in static storage.
struct PinnedObservation
{
    std::size_t faults = 0;                                   ///< How many faults reached the entry.
    std::uintptr_t programCounter = 0;                        ///< The last one's program counter.
    std::uintptr_t executionState = 0;                        ///< The ExecutionState register's value.
    std::uintptr_t instanceContext = 0;                       ///< The InstanceContext register's value.
    std::uintptr_t framePointer = 0;                          ///< The frame pointer's value.
    isoline::platform::testing::PinnedRegisters registers {}; ///< Which registers those are.
    std::uintptr_t resumeAt = 0;                              ///< Where the entry redirects.
};

PinnedObservation pinnedObserved {};

/// Reads the pinned registers and resumes at pinnedObserved.resumeAt.
FaultVerdict observePinned(IFaultContext& context) noexcept
{
    ++pinnedObserved.faults;
    pinnedObserved.programCounter = context.programCounter();
    pinnedObserved.executionState = context.generalRegister(pinnedObserved.registers.executionState);
    pinnedObserved.instanceContext = context.generalRegister(pinnedObserved.registers.instanceContext);
    pinnedObserved.framePointer = context.generalRegister(pinnedObserved.registers.framePointer);
    context.redirect(pinnedObserved.resumeAt);
    return FaultVerdict::Resume;
}

/// Records the fault and resumes at observed.resumeAt.
FaultVerdict observe(IFaultContext& context) noexcept
{
    ++observed.faults;
    observed.kind = context.kind();
    observed.origin = context.origin();
    observed.programCounter = context.programCounter();
    observed.faultAddress = context.faultAddress();
    observed.addressRegister = context.generalRegister(observed.addressRegisterNumber);
    context.redirect(observed.resumeAt);
    return FaultVerdict::Resume;
}

/// The registers a native context of @p architecture holds: x86-64's 16, arm64's x0 … x30 and sp.
[[nodiscard]] std::size_t generalRegistersOf(Architecture architecture) noexcept
{
    switch (architecture)
    {
        case Architecture::X64: return 16;
        case Architecture::Arm64: return 32;
        case Architecture::Other: break;
    }
    return 0;
}

} // namespace

TEST_CASE("FaultContext.registerSlotTablesAreComplete")
{
    // This platform's table names every register of its file, by number, each in a slot of its own (other
    // platforms' tables: their CI jobs).
    auto const rows = isoline::platform::registerSlotRows();
    REQUIRE(rows.size() == generalRegistersOf(ThisPlatform.architecture));
    auto offsets = std::set<std::size_t> {};
    for (auto const [index, row]: core::views::enumerate(rows))
    {
        CHECK(std::cmp_equal(row.number, index));
        CHECK(row.offset % sizeof(uint64_t) == 0);
        CHECK(offsets.insert(row.offset).second);
    }
}

TEST_CASE("FaultContext.realFaultReadsAndRedirects", "[guardpages]")
{
    // A load from an inaccessible page, in hand-encoded code: the entry sees a kernel fault of the system's
    // guard-hit kind at the load, of the page, with the page in the address register, and redirects to the
    // return site of the load's call (a return the shadow stack holds, FaultingCode.hpp), so the call
    // returns. Uninstalled after, every disposition is back.
    if (ThisPlatform.codeMemory == isoline::platform::CodeMemoryKind::Unavailable)
        SKIP("no code can be generated on this platform");
    auto const code = isoline::platform::testing::SealedFaultingCode {};
    auto const page = std::bit_cast<std::uintptr_t>(code.page());
    observed =
        Observation { .addressRegisterNumber = code.addressRegister(), .resumeAt = code.returnAddress() };
    auto& interception = systemFaultInterception();
    REQUIRE(interception.install(&observe).has_value());
    std::ignore = code.load(code.page());
    CHECK(interception.uninstall() == InterceptionState::Removed);

    CHECK(observed.faults == 1);
    // An access violation, or the bus error of the systems that raise SIGBUS for it (GuardHitTable).
    CHECK(isoline::platform::testing::listsKind(
        isoline::platform::testing::guardHitOf(ThisPlatform.system, ThisPlatform.architecture),
        observed.kind));
    CHECK(observed.kind != FaultKind::Other);
    CHECK(observed.origin == FaultOrigin::Kernel);
    CHECK(observed.programCounter == code.faultingInstruction());
    CHECK(observed.faultAddress == page);
    CHECK(observed.addressRegister == page);
}

TEST_CASE("FaultContext.pinnedRegistersReadFromTheirSlots", "[guardpages]")
{
    // PinnedEntry pins three values in the registers generated code pins (x86-64 r15, r14, rbp; arm64 x28,
    // x27, x29), then faults: the context reads each from its own slot of the native register block, and the
    // landing a fault is redirected to restores them, so the call returns -1 with the caller's registers
    // intact. The values are never dereferenced.
    if (ThisPlatform.codeMemory == isoline::platform::CodeMemoryKind::Unavailable)
        SKIP("no code can be generated on this platform");
    auto const registers = isoline::platform::testing::pinnedRegistersOf(ThisPlatform.architecture);
    REQUIRE(registers.has_value());
    auto const code = isoline::platform::testing::SealedFaultingCode {};
    // Distinct in every byte, so that a slot read at a neighbour's offset or half of it differs.
    auto const executionState = std::uintptr_t { 0x1122'3344'5566'7788 };
    auto const instanceContext = std::uintptr_t { 0x2233'4455'6677'8899 };
    auto const framePointer = std::uintptr_t { 0x3344'5566'7788'99AA };
    pinnedObserved = PinnedObservation { .registers = *registers, .resumeAt = code.landingAddress() };
    auto& interception = systemFaultInterception();
    REQUIRE(interception.install(&observePinned).has_value());
    auto const result = code.pinnedEntry(code.page(),
                                         std::bit_cast<void*>(executionState),
                                         std::bit_cast<void*>(instanceContext),
                                         std::bit_cast<void*>(framePointer));
    CHECK(interception.uninstall() == InterceptionState::Removed);

    CHECK(result == -1);
    CHECK(pinnedObserved.faults == 1);
    CHECK(pinnedObserved.programCounter == code.base() + code.pinnedFaultOffset());
    CHECK(pinnedObserved.executionState == executionState);
    CHECK(pinnedObserved.instanceContext == instanceContext);
    CHECK(pinnedObserved.framePointer == framePointer);
}

TEST_CASE("FaultInterception.secondInstallRefuses", "[guardpages]")
{
    // One entry per process: a second install is refused and leaves the first in place; after uninstall,
    // an install succeeds again.
    auto& interception = systemFaultInterception();
    REQUIRE(interception.install(&observe).has_value());
    auto const second = interception.install(&observe);
    REQUIRE_FALSE(second.has_value());
    CHECK(second.error() == InterceptionError::AlreadyIntercepting);
    CHECK(interception.uninstall() == InterceptionState::Removed);
    REQUIRE(interception.install(&observe).has_value());
    CHECK(interception.uninstall() == InterceptionState::Removed);
    // Without an install, nothing to restore.
    CHECK(interception.uninstall() == InterceptionState::Removed);
}

TEST_CASE("FaultInterception.fakeRecordsAndDelivers")
{
    // The fault handler's tests install through the fake: it records installs, refuses a second, delivers a
    // fault to the entry, and refuses as configured.
    auto fake = std::make_unique<isoline::platform::testing::FakeFaultInterception>();
    REQUIRE(fake->install(&observe).has_value());
    CHECK(fake->entry() == &observe);
    auto const second = fake->install(&observe);
    REQUIRE_FALSE(second.has_value());
    CHECK(second.error() == InterceptionError::AlreadyIntercepting);
    auto context = isoline::platform::testing::FakeFaultContext {};
    observed = Observation { .resumeAt = 0x1234 };
    CHECK(fake->fault(context) == FaultVerdict::Resume);
    CHECK(context.redirectedTo == std::optional<std::uintptr_t> { 0x1234 });
    CHECK(fake->uninstall() == InterceptionState::Removed);
    CHECK(fake->fault(context) == FaultVerdict::Chain);
    CHECK(fake->installs() == 2);
    CHECK(fake->uninstalls() == 1);
    std::unique_ptr<isoline::platform::IFaultInterception> const refusing =
        std::make_unique<isoline::platform::testing::FakeFaultInterception>(InterceptionError::InstallRefused,
                                                                            InterceptionState::PassThrough);
    auto const refused = refusing->install(&observe);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == InterceptionError::InstallRefused);
    CHECK(refusing->uninstall() == InterceptionState::PassThrough);
}
