// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <thread>
#include <tuple>
#include <utility>

#include <isoline/HostTarget.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/compiler/machine/FaultSiteLocation.hpp>
#include <isoline/compiler/machine/RegisterRoles.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/execution/CodeRegistry.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/testing/FaultHandlerAccess.hpp>
#include <isoline/execution/testing/SlowFaultContext.hpp>
#include <isoline/platform/FaultContext.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/testing/FakeFaultContext.hpp>
#include <isoline/platform/testing/FakeFaultInterception.hpp>
#include <isoline/platform/testing/FaultingCode.hpp>
#include <isoline/platform/testing/SealedFaultingCode.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>

using isoline::compiler::ExecutionState;
using isoline::compiler::FaultSite;
using isoline::compiler::InstanceContext;
using isoline::compiler::machine::FaultSiteLocation;
using isoline::compiler::machine::FaultSiteLocationKind;
using isoline::compiler::machine::RegisterRoles;
using isoline::execution::CodeRegion;
using isoline::execution::FaultHandler;
using isoline::execution::FaultHandlerConfig;
using isoline::execution::FaultHandlerError;
using isoline::execution::testing::FaultHandlerAccess;
using isoline::platform::FaultVerdict;
using isoline::platform::InterceptionError;
using isoline::platform::ThisPlatform;
using isoline::platform::testing::FakeFaultContext;
using isoline::platform::testing::FakeFaultInterception;
using isoline::platform::testing::SealedFaultingCode;

namespace
{

/// The roles the fake-context tests pin: x86-64's, whatever the host (a fake has 32 registers).
constexpr auto FakeRoles = isoline::compiler::x86_64::X64RegisterRoles;

/// Where the fake code is: an address only, never executed.
constexpr auto CodeBegin = std::uintptr_t { 0x7000'0000 };
constexpr auto CodeBytes = std::uintptr_t { 0x1000 };
constexpr auto SiteOffset = uint32_t { 0x40 };
/// Where the fake guest's entry recorded that a fault resumes (ExecutionState::faultResume).
constexpr auto FaultResume = CodeBegin + 0xF00;

/// The registers PinnedEntry pins on this platform, as the roles a handler reads.
[[nodiscard]] std::optional<RegisterRoles> thisPlatformsRoles()
{
    auto const registers = isoline::platform::testing::pinnedRegistersOf(ThisPlatform.architecture);
    if (!registers)
        return std::nullopt;
    return RegisterRoles { .executionState = registers->executionState,
                           .instanceContext = registers->instanceContext,
                           .framePointer = registers->framePointer };
}

/// A guest at a fault of memory 0, for a fake context: its state, instance, one memory, and the context at
/// the site of a region CodeBegin … CodeBegin + CodeBytes, reading the first byte past the memory's end (a
/// guard hit; a fault inside the accessible bytes chains).
struct FakeGuest
{
    std::array<FaultSite, 1> sites { { { .codeOffset = SiteOffset, .memory = 0 } } };
    ExecutionState state {};
    isoline::runtime::MemoryView memory { .base = std::bit_cast<std::byte*>(std::uintptr_t { 0x1'0000'0000 }),
                                          .bytes = uint64_t { 1 } << 16 };
    std::array<isoline::runtime::MemoryView const*, 1> memories { &memory };
    InstanceContext instance {};
    FakeFaultContext context {};

    FakeGuest()
    {
        state.faultResume = FaultResume;
        instance.memory0 = &memory;
        instance.memories = memories.data();
        context.instructionPointer = CodeBegin + SiteOffset;
        context.accessedAddress = std::bit_cast<std::uintptr_t>(memory.base) + memory.bytes;
        context.registers[FakeRoles.executionState] = std::bit_cast<std::uintptr_t>(&state);
        context.registers[FakeRoles.instanceContext] = std::bit_cast<std::uintptr_t>(&instance);
    }

    /// Its code, as a region to register.
    [[nodiscard]] CodeRegion region() const noexcept
    {
        return CodeRegion { .begin = CodeBegin,
                            .end = CodeBegin + CodeBytes,
                            .sites = sites,
                            .layout = { .reservationBytes = uint64_t { 1 } << 20, .guardBytes = 0 } };
    }
};

} // namespace

TEST_CASE("FaultHandler.secondInstallRefuses")
{
    // One per process: a second install is AlreadyInstalled while the first lives, and succeeds once it is
    // gone. A refused interception installs no handler, uninstalls nothing, and leaves the next install free.
    auto interception = FakeFaultInterception {};
    auto first = FaultHandler::install(FaultHandlerConfig { .roles = FakeRoles }, interception);
    REQUIRE(first.has_value());
    CHECK(interception.entry() != nullptr);
    auto other = FakeFaultInterception {};
    auto const second = FaultHandler::install(FaultHandlerConfig { .roles = FakeRoles }, other);
    REQUIRE_FALSE(second.has_value());
    CHECK(second.error() == FaultHandlerError::AlreadyInstalled);
    CHECK(other.installs() == 0);
    first->reset();
    CHECK(interception.uninstalls() == 1);
    CHECK(interception.entry() == nullptr);

    struct Refusal
    {
        InterceptionError interception;
        FaultHandlerError handler;
    };
    for (auto const refusal:
         { Refusal { InterceptionError::InstallRefused, FaultHandlerError::InstallRefused },
           Refusal { InterceptionError::AlreadyIntercepting, FaultHandlerError::AlreadyInstalled } })
    {
        auto refusing = FakeFaultInterception { refusal.interception };
        auto const refused = FaultHandler::install(FaultHandlerConfig { .roles = FakeRoles }, refusing);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error() == refusal.handler);
        CHECK(refusing.uninstalls() == 0);
    }
    auto again = FaultHandler::install(FaultHandlerConfig { .roles = FakeRoles }, interception);
    CHECK(again.has_value());
}

TEST_CASE("FaultHandler.unregisteredFaultChains")
{
    // The entry chains a fault at no registered code, and resumes one at a registered site as its trap:
    // the trap code written to the guest's ExecutionState and the context redirected to where its entry
    // recorded a fault resumes.
    auto interception = FakeFaultInterception {};
    auto handler =
        FaultHandler::install(FaultHandlerConfig { .maxCodeRegions = 2, .roles = FakeRoles }, interception);
    REQUIRE(handler.has_value());
    auto guest = FakeGuest {};
    CHECK(interception.fault(guest.context) == FaultVerdict::Chain);
    CHECK_FALSE(guest.context.redirectedTo.has_value());
    // Only a converted fault counts (FaultHandlerAccess::convertedFaults()).
    CHECK(FaultHandlerAccess::convertedFaults(**handler) == 0);

    auto registration = (*handler)->registerCode(guest.region());
    REQUIRE(registration.has_value());
    guest.state.stepsLeft = 99;
    CHECK(interception.fault(guest.context) == FaultVerdict::Resume);
    CHECK(FaultHandlerAccess::convertedFaults(**handler) == 1);
    CHECK(guest.context.redirectedTo == FaultResume);
    CHECK(guest.state.pending.kind == isoline::compiler::PendingKind::Trap);
    CHECK(guest.state.pending.code == isoline::runtime::TrapCode::OutOfBoundsMemoryAccess);
    CHECK(guest.state.stepsLeft == 99);

    // A pc outside the region chains again.
    guest.context.redirectedTo.reset();
    guest.context.instructionPointer = CodeBegin + CodeBytes;
    CHECK(interception.fault(guest.context) == FaultVerdict::Chain);
    CHECK_FALSE(guest.context.redirectedTo.has_value());
    CHECK(FaultHandlerAccess::convertedFaults(**handler) == 1);
}

TEST_CASE("FaultHandler.entryWithoutAHandlerChains")
{
    // A fault that reaches the entry once the handler is gone (after the destructor withdrew it, before the
    // interception is uninstalled, or through a chain that still holds the entry) chains.
    auto interception = FakeFaultInterception {};
    auto handler = FaultHandler::install(FaultHandlerConfig { .roles = FakeRoles }, interception);
    REQUIRE(handler.has_value());
    auto const entry = interception.entry();
    REQUIRE(entry != nullptr);
    handler->reset();
    auto guest = FakeGuest {};
    CHECK(entry(guest.context) == FaultVerdict::Chain);
    CHECK_FALSE(guest.context.redirectedTo.has_value());
}

TEST_CASE("FaultHandler.pinnedRegistersAreTheTargetsRoles")
{
    // The registers PinnedEntry pins are the ones each target row's generated code pins, so that the
    // real-fault tests read the guest where a compiled module keeps it.
    for (auto const& row: isoline::compiler::machine::targetRows())
    {
        auto const architecture = row.architecture == isoline::compiler::machine::Architecture::X64
                                      ? isoline::platform::Architecture::X64
                                      : isoline::platform::Architecture::Arm64;
        auto const registers = isoline::platform::testing::pinnedRegistersOf(architecture);
        REQUIRE(registers.has_value());
        CHECK(row.registerRoles
              == RegisterRoles { .executionState = registers->executionState,
                                 .instanceContext = registers->instanceContext,
                                 .framePointer = registers->framePointer });
    }
}

TEST_CASE("FaultHandler.guestFaultBecomesARedirect", "[guardpages]")
{
    // A real fault in PinnedEntry, registered with a site at its load, the guest's ExecutionState, instance
    // and frame in the pinned registers: the handler writes the trap and the countdown into the
    // ExecutionState and resumes at the trap exit (the Landing row), so the call returns -1. The countdown is
    // read from wherever the site says: the ExecutionState, a register, a frame slot.
    if (ThisPlatform.codeMemory == isoline::platform::CodeMemoryKind::Unavailable)
        SKIP("no code can be generated on this platform");
    auto const roles = thisPlatformsRoles();
    REQUIRE(roles.has_value());
    auto const code = SealedFaultingCode {};
    auto state = ExecutionState {};
    auto memory = isoline::runtime::MemoryView { .base = code.page(), .bytes = 0 };
    auto const memories = std::array<isoline::runtime::MemoryView const*, 1> { &memory };
    auto instance = InstanceContext {};
    instance.memory0 = &memory;
    instance.memories = memories.data();
    // The frame pointer at the frame's second slot: displacement +8 reads the third.
    auto frame = std::array<uint64_t, 4> { 0, 0, 777, 0 };

    struct Case
    {
        char const* name = "";
        FaultSiteLocation location {};
        uint64_t expected = 0;
    };
    for (auto const& testCase:
         { Case { "execution state", { .kind = FaultSiteLocationKind::ExecutionState }, 1'234 },
           Case { "register",
                  { .kind = FaultSiteLocationKind::Register, .registerNumber = roles->instanceContext },
                  std::bit_cast<std::uintptr_t>(&instance) },
           Case { "frame slot", { .kind = FaultSiteLocationKind::FrameSlot, .frameDisplacement = 8 }, 777 } })
    {
        INFO(testCase.name);
        auto handler = FaultHandler::install(FaultHandlerConfig { .maxCodeRegions = 4, .roles = roles },
                                             isoline::platform::systemFaultInterception());
        REQUIRE(handler.has_value());
        auto const sites = std::array<FaultSite, 1> { {
            { .codeOffset = static_cast<uint32_t>(code.pinnedFaultOffset()),
              .memory = 0,
              .trap = isoline::runtime::TrapCode::OutOfBoundsMemoryAccess,
              .stepCountdown = testCase.location },
        } };
        auto registration =
            (*handler)->registerCode(CodeRegion { .begin = code.base(),
                                                  .end = code.end(),
                                                  .sites = sites,
                                                  .layout = { .reservationBytes = 4'096, .guardBytes = 0 } });
        REQUIRE(registration.has_value());
        state = ExecutionState {};
        state.stepsLeft = 1'234;
        state.faultResume = code.landingAddress();
        CHECK(code.pinnedEntry(code.page(), &state, &instance, &frame[1]) == -1);
        CHECK(state.pending.kind == isoline::compiler::PendingKind::Trap);
        CHECK(state.pending.code == isoline::runtime::TrapCode::OutOfBoundsMemoryAccess);
        CHECK(state.stepsLeft == testCase.expected);
    }
}

TEST_CASE("FaultHandler.registrationKeepsTheHandlerAlive", "[guardpages]")
{
    // A registration co-owns the handler: dropping the embedder's reference leaves it installed and
    // turning faults into traps; dropping the registration then uninstalls it.
    if (ThisPlatform.codeMemory == isoline::platform::CodeMemoryKind::Unavailable)
        SKIP("no code can be generated on this platform");
    auto const roles = thisPlatformsRoles();
    REQUIRE(roles.has_value());
    auto const code = SealedFaultingCode {};
    auto state = ExecutionState {};
    state.faultResume = code.landingAddress();
    auto memory = isoline::runtime::MemoryView { .base = code.page(), .bytes = 0 };
    auto const memories = std::array<isoline::runtime::MemoryView const*, 1> { &memory };
    auto instance = InstanceContext {};
    instance.memory0 = &memory;
    instance.memories = memories.data();
    auto frame = std::array<uint64_t, 2> {};
    auto const sites = std::array<FaultSite, 1> { {
        { .codeOffset = static_cast<uint32_t>(code.pinnedFaultOffset()), .memory = 0 },
    } };

    auto& interception = isoline::platform::systemFaultInterception();
    auto handler =
        FaultHandler::install(FaultHandlerConfig { .maxCodeRegions = 4, .roles = roles }, interception);
    REQUIRE(handler.has_value());
    auto const alive = std::weak_ptr<FaultHandler> { *handler };
    auto registration = std::optional { (*handler)->registerCode(
        CodeRegion { .begin = code.base(),
                     .end = code.end(),
                     .sites = sites,
                     .layout = { .reservationBytes = 4'096, .guardBytes = 0 } }) };
    REQUIRE(registration->has_value());
    handler->reset();
    CHECK_FALSE(alive.expired());
    auto const whileRegistered = FaultHandler::install(FaultHandlerConfig { .roles = roles }, interception);
    REQUIRE_FALSE(whileRegistered.has_value());
    CHECK(whileRegistered.error() == FaultHandlerError::AlreadyInstalled);
    CHECK(code.pinnedEntry(code.page(), &state, &instance, &frame[1]) == -1);
    CHECK(state.pending.kind == isoline::compiler::PendingKind::Trap);

    registration.reset();
    CHECK(alive.expired());
    auto const afterwards = FaultHandler::install(FaultHandlerConfig { .roles = roles }, interception);
    CHECK(afterwards.has_value());
}

using isoline::execution::testing::finishesWithin;
using isoline::execution::testing::SlowFaultContext;

TEST_CASE("FaultHandler.destructionWaitsForAFaultInFlight", "[threading]")
{
    // A fault inside the entry when the last reference goes: the destructor returns only after the entry
    // has, so the entry never reads a registry already destroyed. Each wait has a deadline of the test's
    // own, so that a count left behind fails a named check.
    auto interception = FakeFaultInterception {};
    auto handler = FaultHandler::install(FaultHandlerConfig { .roles = FakeRoles }, interception);
    REQUIRE(handler.has_value());
    auto const context = SlowFaultContext { CodeBegin + SiteOffset };
    auto faulting = std::thread { [&interception, context] {
        auto faultContext = context;
        std::ignore = interception.fault(faultContext);
    } };
    faulting.detach();
    REQUIRE(context.waitUntilEntered());
    // When the destructor returns, the entry's read of the context has returned: it waited.
    auto leftFirst = std::make_shared<std::atomic<bool>>(false);
    auto const destroyedInTime = finishesWithin(
        std::chrono::seconds { 10 }, [handler = std::move(*handler), context, leftFirst]() mutable {
            handler.reset();
            leftFirst->store(context.left(), std::memory_order_seq_cst);
        });
    REQUIRE(destroyedInTime);
    CHECK(leftFirst->load());
}

namespace
{

/// An interception whose install() refuses only after a fault reached the entry it was given: the fault is
/// still in flight (SlowFaultContext) when the refused handler is destroyed.
class RefusesWithAFaultInFlight final: public isoline::platform::IFaultInterception
{
  public:
    [[nodiscard]] std::expected<void, InterceptionError> install(
        isoline::platform::FaultEntry entry) noexcept override
    {
        auto context = _context;
        std::thread { [entry, context]() mutable { std::ignore = entry(context); } }.detach();
        std::ignore = _context.waitUntilEntered();
        return std::unexpected { InterceptionError::AlreadyIntercepting };
    }

    [[nodiscard]] isoline::platform::InterceptionState uninstall() noexcept override
    {
        ++_uninstalls;
        return isoline::platform::InterceptionState::Removed;
    }

    /// Whether the fault reached the entry.
    [[nodiscard]] bool entered() const noexcept { return _context.entered(); }

    /// Whether the entry's read of the context has returned.
    [[nodiscard]] bool left() const noexcept { return _context.left(); }

    /// How many times uninstall() was called.
    [[nodiscard]] std::size_t uninstalls() const noexcept { return _uninstalls; }

  private:
    SlowFaultContext _context { CodeBegin + SiteOffset };
    std::size_t _uninstalls = 0;
};

} // namespace

TEST_CASE("FaultHandler.refusedInstallWaitsForAFaultInFlight", "[threading]")
{
    // install() publishes the handler before the interception goes in; a fault that found it there is
    // still in the entry when the interception refuses. The refused handler, destroyed before install()
    // returns, waits for it: the entry returns first, and nothing is uninstalled.
    auto interception = RefusesWithAFaultInFlight {};
    auto leftFirst = std::make_shared<std::atomic<bool>>(false);
    auto refused = std::make_shared<std::atomic<bool>>(false);
    auto const installedInTime =
        finishesWithin(std::chrono::seconds { 10 }, [&interception, leftFirst, refused] {
            auto const installed =
                FaultHandler::install(FaultHandlerConfig { .roles = FakeRoles }, interception);
            leftFirst->store(interception.left(), std::memory_order_seq_cst);
            refused->store(!installed.has_value(), std::memory_order_seq_cst);
        });
    REQUIRE(installedInTime);
    CHECK(refused->load());
    CHECK(interception.entered());
    CHECK(leftFirst->load());
    CHECK(interception.uninstalls() == 0);
}

TEST_CASE("FaultHandler.defaultRolesAreTheHostTargets")
{
    // A config naming no roles takes the host target's: the registers its generated code pins. A host no
    // backend generates code for has none to take, and install() says so rather than read rax three times.
    auto interception = FakeFaultInterception {};
    auto const handler = FaultHandler::install(FaultHandlerConfig {}, interception);
    if (auto const* const row = isoline::compiler::machine::targetRowOf(isoline::HostArchitecture);
        row != nullptr)
    {
        REQUIRE(handler.has_value());
        CHECK((*handler)->roles() == row->registerRoles);
    }
    else
    {
        REQUIRE_FALSE(handler.has_value());
        CHECK(handler.error() == FaultHandlerError::NoHostTarget);
        CHECK(interception.installs() == 0);
    }
}
