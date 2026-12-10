// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <variant>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/compiler/machine/FaultSiteLocation.hpp>
#include <isoline/compiler/machine/RegisterRoles.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/execution/CodeRegistry.hpp>
#include <isoline/execution/FaultClassification.hpp>
#include <isoline/platform/FaultContext.hpp>
#include <isoline/platform/testing/FakeFaultContext.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>

using isoline::binary::Sharing;
using isoline::compiler::ExecutionState;
using isoline::compiler::FaultSite;
using isoline::compiler::InstanceContext;
using isoline::compiler::machine::FaultSiteLocation;
using isoline::compiler::machine::FaultSiteLocationKind;
using isoline::execution::ChainFault;
using isoline::execution::classifyFault;
using isoline::execution::CodeRegion;
using isoline::execution::CodeRegistry;
using isoline::execution::FaultDecision;
using isoline::execution::TrapAtFault;
using isoline::platform::FaultKind;
using isoline::platform::FaultOrigin;
using isoline::platform::testing::FakeFaultContext;
using isoline::runtime::TrapCode;

namespace
{

/// x86-64's pinned registers: r15, r14, rbp.
constexpr auto Roles = isoline::compiler::x86_64::X64RegisterRoles;

/// Where the fake code and memories are: addresses only, never dereferenced.
constexpr auto CodeBegin = std::uintptr_t { 0x7000'0000 };
constexpr auto CodeBytes = std::uintptr_t { 0x1000 };
/// Where the guest's entry recorded that a fault resumes (ExecutionState::faultResume): outside the code, as
/// the trampoline's return site may be another module's.
constexpr auto FaultResume = std::uintptr_t { 0x7100'0F00 };
constexpr auto MemoryZeroBase = std::uintptr_t { 0x1'0000'0000 };
constexpr auto MemoryOneBase = std::uintptr_t { 0x3'0000'0000 };

/// A layout whose reservation is smaller than a grown memory may be: IndexOnly's.
constexpr auto Layout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20,
                                                         .guardBytes = uint64_t { 64 } << 10 };

/// A guest at a fault: its ExecutionState, its instance's two memories, a frame, a registry holding its code
/// with three sites (memory 0 at 0x10, memory 1 at 0x20, memory 0 at 0x30), and a fake context at the first
/// site, reading memory 0's base, the pinned registers pointing at all of it.
struct Guest
{
    std::array<FaultSite, 3> sites { {
        { .codeOffset = 0x10, .memory = 0 },
        { .codeOffset = 0x20, .memory = 1 },
        { .codeOffset = 0x30, .memory = 0 },
    } };
    ExecutionState state {};
    isoline::runtime::MemoryView memoryZero { .base = std::bit_cast<std::byte*>(MemoryZeroBase),
                                              .bytes = uint64_t { 2 } << 16 };
    isoline::runtime::MemoryView memoryOne { .base = std::bit_cast<std::byte*>(MemoryOneBase),
                                             .bytes = uint64_t { 4 } << 20 };
    std::array<isoline::runtime::MemoryView const*, 2> memories { &memoryZero, &memoryOne };
    std::array<Sharing, 2> sharing { Sharing::Unshared, Sharing::Unshared };
    InstanceContext instance {};
    std::array<uint64_t, 4> frame {};
    CodeRegistry registry { 4 };
    isoline::execution::CodeRegistration registration;
    FakeFaultContext context {};

    Guest(): Guest(Sharing::Unshared) {}

    /// The guest, its memory 1 shared as @p memoryOneSharing says.
    explicit Guest(Sharing memoryOneSharing):
        sharing { Sharing::Unshared, memoryOneSharing }, registration { [this] {
            auto added = registry.add(CodeRegion { .begin = CodeBegin,
                                                   .end = CodeBegin + CodeBytes,
                                                   .sites = sites,
                                                   .layout = Layout,
                                                   .sharing = sharing },
                                      nullptr);
            REQUIRE(added.has_value());
            return std::move(*added);
        }() }
    {
        state.stepsLeft = 1'234;
        state.faultResume = FaultResume;
        instance.memory0 = &memoryZero;
        instance.memories = memories.data();
        context.instructionPointer = CodeBegin + 0x10;
        // The first byte past memory 0's accessible bytes: where its guard begins.
        context.accessedAddress = MemoryZeroBase + (uint64_t { 2 } << 16);
        context.registers[Roles.executionState] = std::bit_cast<std::uintptr_t>(&state);
        context.registers[Roles.instanceContext] = std::bit_cast<std::uintptr_t>(&instance);
        // The frame pointer at the frame's second slot: displacement -8 reads the first, +8 the third.
        context.registers[Roles.framePointer] = std::bit_cast<std::uintptr_t>(&frame[1]);
    }

    /// What classifyFault() decides of the context.
    [[nodiscard]] FaultDecision decision() const noexcept { return classifyFault(context, registry, Roles); }

    /// Whether it chains.
    [[nodiscard]] bool chains() const noexcept { return decision() == FaultDecision { ChainFault {} }; }
};

} // namespace

TEST_CASE("FaultClassification.aFaultInsideTheAccessibleBytesChains")
{
    // A fault at a site whose address lies inside the memory's accessible bytes is no out-of-bounds access:
    // a truncated file behind a provided memory (macOS), or a host tracking writes by page protection. It
    // chains to whatever was installed before, never becomes the guest's trap. Only the last
    // MaximumAccessBytes − 1 bytes before the end count as the guard's, for an access straddling the end.
    auto guest = Guest {};
    auto const end = MemoryZeroBase + static_cast<std::uintptr_t>(guest.memoryZero.bytes);
    for (auto const address:
         { MemoryZeroBase, MemoryZeroBase + 4'096, end - isoline::runtime::MaximumAccessBytes })
    {
        CAPTURE(address - MemoryZeroBase);
        guest.context.accessedAddress = address;
        CHECK(guest.chains());
    }
    for (auto const address: { end - (isoline::runtime::MaximumAccessBytes - 1U), end - 1, end })
    {
        CAPTURE(address - MemoryZeroBase);
        guest.context.accessedAddress = address;
        CHECK_FALSE(guest.chains());
    }
}

TEST_CASE("FaultClassification.classifiesOnlyRecordedSitesInTheirMemory")
{
    auto guest = Guest {};
    SECTION("a kernel fault at a site, in its memory, traps")
    {
        CHECK(guest.decision()
              == FaultDecision { TrapAtFault {
                  .resume = FaultResume, .trap = TrapCode::OutOfBoundsMemoryAccess, .stepsLeft = 1'234 } });
        // The last byte of the reach: max(reservation 1 MiB, bytes 128 KiB) + guard 64 KiB.
        guest.context.accessedAddress = MemoryZeroBase + Layout.reservationBytes + Layout.guardBytes - 1;
        CHECK_FALSE(guest.chains());
        // A bus error at a site is a guard hit too (macOS, FreeBSD).
        guest.context.faultKind = FaultKind::BusError;
        CHECK_FALSE(guest.chains());
    }
    SECTION("a site's own memory, not memory 0")
    {
        // The site at 0x20 accesses memory 1: its range, not memory 0's.
        guest.context.instructionPointer = CodeBegin + 0x20;
        guest.context.accessedAddress = MemoryOneBase + guest.memoryOne.bytes + 16;
        CHECK_FALSE(guest.chains());
        guest.context.accessedAddress = MemoryZeroBase + guest.memoryZero.bytes + 16;
        CHECK(guest.chains());
        // Memory 1 grew past the reservation: its bytes reach further, and so does the guard after them.
        guest.context.accessedAddress = MemoryOneBase + guest.memoryOne.bytes + Layout.guardBytes - 1;
        CHECK_FALSE(guest.chains());
        guest.context.accessedAddress = MemoryOneBase + guest.memoryOne.bytes + Layout.guardBytes;
        CHECK(guest.chains());
    }
    SECTION("between sites, outside every region")
    {
        for (auto const pc: { CodeBegin + 0x11, CodeBegin + 0x0F, CodeBegin + 0x40, CodeBegin })
        {
            guest.context.instructionPointer = pc;
            CHECK(guest.chains());
        }
        guest.context.instructionPointer = CodeBegin + CodeBytes + 0x10;
        CHECK(guest.chains());
        guest.context.instructionPointer = 0x10;
        CHECK(guest.chains());
    }
    SECTION("below the base or past the reach")
    {
        guest.context.accessedAddress = MemoryZeroBase - 1;
        CHECK(guest.chains());
        guest.context.accessedAddress = MemoryZeroBase + Layout.reservationBytes + Layout.guardBytes;
        CHECK(guest.chains());
        guest.context.accessedAddress = 0;
        CHECK(guest.chains());
    }
    SECTION("a pc past what a site's 32-bit offset reaches")
    {
        // A region larger than 4 GiB (no compiled module is one): a pc 2^32 past a site's offset is not it.
        auto huge = CodeRegistry { 1 };
        auto const registration = huge.add(CodeRegion { .begin = CodeBegin,
                                                        .end = CodeBegin + (std::uintptr_t { 1 } << 33),
                                                        .sites = guest.sites,
                                                        .layout = Layout },
                                           nullptr);
        REQUIRE(registration.has_value());
        guest.context.instructionPointer = CodeBegin + (std::uintptr_t { 1 } << 32) + 0x10;
        CHECK(classifyFault(guest.context, huge, Roles) == FaultDecision { ChainFault {} });
        guest.context.instructionPointer = CodeBegin + 0x10;
        CHECK(classifyFault(guest.context, huge, Roles) != FaultDecision { ChainFault {} });
    }
    SECTION("a fault of another kind")
    {
        guest.context.faultKind = FaultKind::Other;
        CHECK(guest.chains());
    }
    SECTION("no execution state, instance or memory view")
    {
        guest.memories[0] = nullptr;
        CHECK(guest.chains());
        guest.memories[0] = &guest.memoryZero;
        guest.memoryZero.base = nullptr;
        CHECK(guest.chains());
        guest.memoryZero.base = std::bit_cast<std::byte*>(MemoryZeroBase);
        guest.instance.memories = nullptr;
        CHECK(guest.chains());
        guest.instance.memories = guest.memories.data();
        guest.context.registers[Roles.instanceContext] = 0;
        CHECK(guest.chains());
        guest.context.registers[Roles.instanceContext] = std::bit_cast<std::uintptr_t>(&guest.instance);
        guest.context.registers[Roles.executionState] = 0;
        CHECK(guest.chains());
    }
    SECTION("an entry that recorded no resumption")
    {
        // No trampoline entered: nowhere a fault could resume.
        guest.state.faultResume = 0;
        CHECK(guest.chains());
    }
}

TEST_CASE("FaultClassification.aSharedMemorysFaultTrapsAnywhereInItsReservation")
{
    // Memory 1 shared: another thread may grow it between the access and the handler's read of its length,
    // committing the very page the access faulted on. The access still happened before that grow, so a
    // fault in its committed bytes is the guest's trap too, wherever the reservation reaches:
    // max(reservation, the memory32 index range) + guard (D4). This pins runtime::ISharedMemoryReservation's
    // fault contract, an embedder's reservation included: no fault there reaches another handler.
    auto guest = Guest { Sharing::Shared };
    guest.context.instructionPointer = CodeBegin + 0x20;
    SECTION("inside the bytes a racing grow committed, it traps")
    {
        guest.context.accessedAddress = MemoryOneBase + 16;
        CHECK(guest.decision()
              == FaultDecision { TrapAtFault {
                  .resume = FaultResume, .trap = TrapCode::OutOfBoundsMemoryAccess, .stepsLeft = 1'234 } });
        // Its length past the fault already, as the grow left it: still the guest's.
        guest.memoryOne.bytes = uint64_t { 1 } << 30;
        guest.context.accessedAddress = MemoryOneBase + (uint64_t { 1 } << 29);
        CHECK_FALSE(guest.chains());
    }
    SECTION("its reach is the memory32 index range and the guard, past a smaller layout reservation")
    {
        guest.context.accessedAddress = MemoryOneBase + (uint64_t { 1 } << 32) + Layout.guardBytes - 1;
        CHECK_FALSE(guest.chains());
        guest.context.accessedAddress = MemoryOneBase + (uint64_t { 1 } << 32) + Layout.guardBytes;
        CHECK(guest.chains());
        guest.context.accessedAddress = MemoryOneBase - 1;
        CHECK(guest.chains());
    }
    SECTION("the unshared memory 0 keeps its own rule")
    {
        guest.context.instructionPointer = CodeBegin + 0x10;
        guest.context.accessedAddress = MemoryZeroBase + 16;
        CHECK(guest.chains());
    }
    SECTION("a view without a base reaches nothing")
    {
        guest.context.accessedAddress = MemoryOneBase + 16;
        guest.memoryOne.base = nullptr;
        CHECK(guest.chains());
    }
}

TEST_CASE("FaultClassification.sentSignalAtASiteChains")
{
    // A SIGSEGV sent with kill or tgkill while the thread stands at a site, its si_addr aliasing a pid that
    // happens to lie in the memory: never a guest's trap.
    auto guest = Guest {};
    REQUIRE_FALSE(guest.chains());
    guest.context.faultOrigin = FaultOrigin::Sent;
    CHECK(guest.chains());
    guest.context.faultKind = FaultKind::BusError;
    CHECK(guest.chains());
}

TEST_CASE("FaultClassification.readsTheCountdownFromItsLocation")
{
    // Each location kind's row: the execution state, a register of the context, a frame slot at a
    // displacement from the frame pointer, below it and above it.
    struct Row
    {
        FaultSiteLocation location; ///< Where the site records the countdown.
        uint64_t expected;          ///< What the classification must read there.
    };
    auto guest = Guest {};
    guest.frame = { 11, 22, 33, 44 };
    guest.context.registers[3] = 5'678;
    auto const rows = std::to_array<Row>({
        { .location = { .kind = FaultSiteLocationKind::ExecutionState }, .expected = 1'234 },
        { .location = { .kind = FaultSiteLocationKind::Register, .registerNumber = 3 }, .expected = 5'678 },
        { .location = { .kind = FaultSiteLocationKind::FrameSlot, .frameDisplacement = -8 }, .expected = 11 },
        { .location = { .kind = FaultSiteLocationKind::FrameSlot, .frameDisplacement = 16 }, .expected = 44 },
    });
    for (auto const& row: rows)
    {
        INFO("kind " << static_cast<int>(row.location.kind) << " displacement "
                     << row.location.frameDisplacement);
        guest.sites[0].stepCountdown = row.location;
        auto const decision = guest.decision();
        REQUIRE(std::holds_alternative<TrapAtFault>(decision));
        CHECK(std::get<TrapAtFault>(decision).stepsLeft == row.expected);
    }
}

TEST_CASE("FaultClassification.applyTrapWritesStateAndRedirects")
{
    // The countdown and the trap, as a trap site writes them (kind, code, no subject), and the thread resumes
    // at the return site its entry recorded; nothing else of the state changes.
    STATIC_CHECK(std::is_trivially_copyable_v<isoline::compiler::PendingAbrupt>);
    STATIC_CHECK(std::is_trivially_copyable_v<decltype(ExecutionState::stepsLeft)>);
    auto guest = Guest {};
    guest.state.pending.subject = isoline::compiler::SubjectPresence::Present;
    guest.state.pending.subjectBits = 99;
    guest.state.callDepthLeft = 7;
    guest.state.stackValuesLeft = 5;
    auto const trap =
        TrapAtFault { .resume = FaultResume, .trap = TrapCode::OutOfBoundsMemoryAccess, .stepsLeft = 42 };
    isoline::execution::applyTrap(guest.context, trap, Roles);
    CHECK(guest.state.stepsLeft == 42);
    CHECK(guest.state.pending.kind == isoline::compiler::PendingKind::Trap);
    CHECK(guest.state.pending.code == TrapCode::OutOfBoundsMemoryAccess);
    CHECK(guest.state.pending.subject == isoline::compiler::SubjectPresence::Absent);
    CHECK(guest.state.pending.subjectBits == 99);
    CHECK(guest.state.callDepthLeft == 7);
    CHECK(guest.state.stackValuesLeft == 5);
    REQUIRE(guest.context.redirectedTo.has_value());
    CHECK(*guest.context.redirectedTo == FaultResume);
}
