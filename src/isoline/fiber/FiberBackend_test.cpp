// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <utility>

#include <isoline/execution/testing/RequireShadowStacks.hpp>
#include <isoline/fiber/Fiber.hpp>
#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberBackendChoice.hpp>
#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/FiberSanitizerChoice.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/FiberStackAllocator.hpp>
#include <isoline/fiber/ShadowStackAllocator.hpp>
#include <isoline/fiber/SwitchFiberAbi.hpp>
#include <isoline/fiber/testing/FakeShadowStackAllocator.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/VirtualMemory.hpp>

using isoline::execution::testing::requireShadowStacks;
using isoline::fiber::backendOf;
using isoline::fiber::compiledFiberBackends;
using isoline::fiber::Fiber;
using isoline::fiber::FiberBackend;
using isoline::fiber::FiberBackendRow;
using isoline::fiber::fiberBackendRow;
using isoline::fiber::FiberBackendTable;
using isoline::fiber::FiberError;
using isoline::fiber::FiberMain;
using isoline::fiber::FiberSanitizerHooks;
using isoline::fiber::FiberStack;
using isoline::fiber::FiberStackConfig;
using isoline::fiber::FiberState;
using isoline::fiber::HostFiberBackend;
using isoline::fiber::hostFiberBackend;
using isoline::fiber::HostFiberSanitizerHooks;
using isoline::fiber::IFiberBackend;
using isoline::fiber::IFiberSwitcher;
using isoline::fiber::LastFiberBackend;
using isoline::fiber::ResumeSignal;
using isoline::fiber::ShadowStackToken;
using isoline::fiber::StackPlacement;
using isoline::fiber::SwitchEntry;
using isoline::fiber::SwitchFrame;
using isoline::fiber::SystemFiberStackAllocator;
using isoline::fiber::UnderShadowStack;
using isoline::fiber::testing::FakeShadowStackAllocator;
using isoline::fiber::testing::requireFiberBackends;
using isoline::fiber::testing::runningFiberBackends;
using isoline::fiber::testing::SystemFiberStacks;
using isoline::platform::Architecture;
using isoline::platform::OperatingSystem;
using isoline::platform::ShadowStackEnforcement;
using isoline::platform::SystemVirtualMemory;
using isoline::platform::ThisPlatform;

TEST_CASE("FiberBackend.tableHoldsOneRowPerBackend")
{
    STATIC_CHECK(
        isoline::meta::firstMisplacedRow<LastFiberBackend>(FiberBackendTable, &FiberBackendRow::backend)
        == isoline::meta::NoMisplacedRow);
    for (auto const& row: FiberBackendTable)
    {
        CHECK_FALSE(row.name.empty());
        CHECK_FALSE(row.notes.empty());
    }
}

TEST_CASE("FiberBackend.hostIsCompiled")
{
    REQUIRE_FALSE(compiledFiberBackends().empty());
    CHECK(compiledFiberBackends().front() == hostFiberBackend());
    CHECK(std::ranges::count(compiledFiberBackends(), FiberBackend::None) == 1);
    for (auto const backend: compiledFiberBackends())
        CHECK(backendOf(backend).kind() == backend);
}

TEST_CASE("FiberBackend.hostIsTheConfiguresRow")
{
    // cmake/IsolineFiberBackend.cmake's rows: Windows' fibers on Windows; the assembly on the POSIX systems
    // of the two architectures it is written for; the C library's contexts on Linux and FreeBSD elsewhere;
    // none on the rest. The configure decides once per build, so a build for several architectures at once
    // (architecture `several`) matches only the `*` rows, whatever architecture one slice of it is compiled
    // for: UContext on Linux and FreeBSD, None on macOS (a universal build).
    auto const severalArchitectures = ISOLINE_TEST_SEVERAL_ARCHITECTURES != 0;
    auto const assemblyArchitecture =
        ThisPlatform.architecture == Architecture::X64 || ThisPlatform.architecture == Architecture::Arm64;
    auto const contextsSystem =
        ThisPlatform.system == OperatingSystem::Linux || ThisPlatform.system == OperatingSystem::FreeBSD;
    auto const expected = [&] {
        if (ThisPlatform.system == OperatingSystem::Windows)
            return FiberBackend::WindowsFiber;
        if (!severalArchitectures && assemblyArchitecture)
            return FiberBackend::Switch;
        return contextsSystem ? FiberBackend::UContext : FiberBackend::None;
    }();
    CHECK(hostFiberBackend() == expected);
}

TEST_CASE("FiberBackend.noneRefuses")
{
    auto memory = SystemVirtualMemory {};
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Off };
    auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
    auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
    REQUIRE(stack.has_value());
    auto const fiber = Fiber::create(backendOf(FiberBackend::None), std::move(*stack), {});
    REQUIRE_FALSE(fiber.has_value());
    CHECK(fiber.error() == FiberError::Unsupported);
}

namespace
{

/// A fiber main that is never run.
void unrunMain(void* /*argument*/) noexcept
{
}

} // namespace

TEST_CASE("FiberBackend.refusesAStackPlacedTheOtherWay")
{
    // Each backend that runs fibers runs them only on stacks placed as its row says: an Isoline-placed one
    // for Switch and UContext, whose switch needs the stack's bounds; an OS-placed one for WindowsFiber,
    // whose CreateFiberEx reserves its own. The refusal is the backend's own (prepare()), before it sets
    // anything up.
    requireFiberBackends();
    auto memory = SystemVirtualMemory {};
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Off };
    auto isolinePlaced = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
    for (auto const kind: runningFiberBackends())
    {
        CAPTURE(fiberBackendRow(kind).name);
        auto stack = [&] {
            if (fiberBackendRow(kind).stackPlacement == StackPlacement::System)
                return isolinePlaced.allocate(FiberStackConfig { .usableBytes = 65'536 });
            return std::expected<FiberStack, FiberError> { FiberStack::systemPlaced(65'536) };
        }();
        REQUIRE(stack.has_value());
        REQUIRE(stack->placement() != fiberBackendRow(kind).stackPlacement);
        auto const switcher = backendOf(kind).prepare(*stack, &unrunMain, nullptr);
        REQUIRE_FALSE(switcher.has_value());
        CHECK(switcher.error() == FiberError::Unsupported);
    }
}

namespace
{

/// A backend that answers @c Backend as its kind, counts its preparations and refuses each with
/// SystemRefused.
template <FiberBackend Backend>
class UnpreparedBackend final: public IFiberBackend
{
  public:
    [[nodiscard]] FiberBackend kind() const noexcept override { return Backend; }

    [[nodiscard]] std::expected<std::unique_ptr<IFiberSwitcher>, FiberError> prepare(
        FiberStack& /*stack*/, FiberMain /*main*/, void* /*argument*/) noexcept override
    {
        ++_preparations;
        return std::unexpected { FiberError::SystemRefused };
    }

    /// How often prepare() was called.
    [[nodiscard]] int preparations() const noexcept { return _preparations; }

  private:
    int _preparations = 0; ///< How often prepare() was called.
};

} // namespace

TEST_CASE("FiberBackend.onlyUContextIsRefusedUnderAShadowStack")
{
    for (auto const& row: FiberBackendTable)
        CHECK((row.underShadowStack == UnderShadowStack::Refused) == (row.backend == FiberBackend::UContext));
}

TEST_CASE("FiberBackend.onlyWindowsFibersLeaveShadowStacksToTheOs")
{
    // SwitchToFiber switches the fiber's shadow stack, which the OS keeps (/CETCOMPAT); every other backend
    // that runs under one switches the region Isoline maps for the stack.
    for (auto const& row: FiberBackendTable)
        CHECK((row.underShadowStack == UnderShadowStack::SwitchedByOs)
              == (row.backend == FiberBackend::WindowsFiber));
}

TEST_CASE("FiberBackend.ucontextRefusesAStackWithAShadowStack")
{
    // Fiber::create refuses it before the backend prepares anything (UContext's prepare() refuses it too):
    // under a shadow stack, the C library's contexts would switch the stack but not its shadow stack.
    auto memory = SystemVirtualMemory {};
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced };
    auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
    auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
    REQUIRE(stack.has_value());
    REQUIRE(stack->shadowStack().has_value());
    auto backend = UnpreparedBackend<FiberBackend::UContext> {};
    auto const fiber = Fiber::create(backend, std::move(*stack), {});
    REQUIRE_FALSE(fiber.has_value());
    CHECK(fiber.error() == FiberError::Unsupported);
    CHECK(backend.preparations() == 0);
}

TEST_CASE("FiberBackend.ucontextIsPreparedWithoutAShadowStack")
{
    auto memory = SystemVirtualMemory {};
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Off };
    auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
    auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
    REQUIRE(stack.has_value());
    auto backend = UnpreparedBackend<FiberBackend::UContext> {};
    auto const fiber = Fiber::create(backend, std::move(*stack), {});
    REQUIRE_FALSE(fiber.has_value());
    CHECK(fiber.error() == FiberError::SystemRefused);
    CHECK(backend.preparations() == 1);
}

TEST_CASE("FiberBackend.createRenewsOnlyASpentShadowStack")
{
    auto memory = SystemVirtualMemory {};
    auto backend = UnpreparedBackend<FiberBackend::Switch> {};

    SECTION("spent: renewed before the backend prepares the fiber")
    {
        auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced };
        auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
        auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
        REQUIRE(stack.has_value());
        stack->markShadowStackEntered();
        CHECK(Fiber::create(backend, std::move(*stack), {}).error() == FiberError::SystemRefused);
        CHECK(shadow.mapped().size() == 2);
        CHECK(backend.preparations() == 1);
    }

    SECTION("fresh: kept, as a never started fiber's is")
    {
        auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced };
        auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
        auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
        REQUIRE(stack.has_value());
        CHECK(Fiber::create(backend, std::move(*stack), {}).error() == FiberError::SystemRefused);
        CHECK(shadow.mapped().size() == 1);
        CHECK(backend.preparations() == 1);
    }

    SECTION("with a backend owned as one")
    {
        auto const owned =
            std::unique_ptr<IFiberBackend> { std::make_unique<UnpreparedBackend<FiberBackend::Switch>>() };
        auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Off };
        auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
        auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
        REQUIRE(stack.has_value());
        CHECK(Fiber::create(*owned, std::move(*stack), {}).error() == FiberError::SystemRefused);
        CHECK(shadow.calls().empty());
    }

    SECTION("a refused renewal refuses the fiber")
    {
        auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced, 2 };
        auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
        auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
        REQUIRE(stack.has_value());
        stack->markShadowStackEntered();
        auto const fiber = Fiber::create(backend, std::move(*stack), {});
        REQUIRE_FALSE(fiber.has_value());
        CHECK(fiber.error() == FiberError::ShadowStackUnavailable);
        CHECK(backend.preparations() == 0);
    }
}

TEST_CASE("FiberBackend.switchPreparesAStackWithAShadowStack")
{
    // The switcher takes the token's place from the region; it is never run, as the region is made up.
    if (std::ranges::count(compiledFiberBackends(), FiberBackend::Switch) == 0)
        SKIP("this build has no switch backend");
    auto memory = SystemVirtualMemory {};
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced };
    auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
    auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
    REQUIRE(stack.has_value());
    auto const region = *stack->shadowStack();
    CHECK(isoline::fiber::initialShadowStackPointer(region, Architecture::X64) == region.top());
    CHECK(isoline::fiber::initialShadowStackPointer(region, Architecture::Arm64) == region.top() - 8);
    auto const switcher = backendOf(FiberBackend::Switch).prepare(*stack, &unrunMain, nullptr);
    REQUIRE(switcher.has_value());
    CHECK_FALSE((*switcher)->runsTheCaller());
}

TEST_CASE("FiberBackend.retireTellsARunStackFromAFreshOne")
{
    // Only a fiber that ran spent its stack's token: an unstarted one's is kept, so that its stack's next
    // fiber maps no shadow stack anew. The regions are made up, which the switch touches only where the
    // process runs on a shadow stack.
    if (std::ranges::count(compiledFiberBackends(), FiberBackend::Switch) == 0)
        SKIP("this build has no switch backend");
    if (isoline::platform::makeSystemShadowStackStatus()->enforcement() == ShadowStackEnforcement::Enforced)
        SKIP("this process runs on a shadow stack, which a made-up region cannot stand in for");
    auto& backend = backendOf(FiberBackend::Switch);
    auto memory = SystemVirtualMemory {};
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced };
    auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
    auto allocated = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
    REQUIRE(allocated.has_value());

    auto unstarted = Fiber::create(backend, std::move(*allocated), [](Fiber&) {});
    REQUIRE(unstarted.has_value());
    auto fresh = Fiber::retire(std::move(*unstarted));
    CHECK(fresh.shadowStackToken() == ShadowStackToken::Fresh);

    auto runs = 0;
    auto run = Fiber::create(backend, std::move(fresh), [&runs](Fiber&) { ++runs; });
    REQUIRE(run.has_value());
    CHECK(shadow.mapped().size() == 1);
    CHECK((*run)->resume(ResumeSignal::Continue) == FiberState::Finished);
    CHECK(runs == 1);
    auto spent = Fiber::retire(std::move(*run));
    CHECK(spent.shadowStackToken() == ShadowStackToken::Spent);

    auto const next = Fiber::create(backend, std::move(spent), [](Fiber&) {});
    REQUIRE(next.has_value());
    CHECK(shadow.mapped().size() == 2);
}

TEST_CASE("FiberBackend.ucontextPrepareRefusesAStackWithAShadowStack")
{
    // The UContext backend refuses it itself too, so that a direct caller of prepare() gets no switcher.
    if (std::ranges::count(compiledFiberBackends(), FiberBackend::UContext) == 0)
        SKIP("this build has no ucontext backend");
    auto memory = SystemVirtualMemory {};
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced };
    auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
    auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
    REQUIRE(stack.has_value());
    REQUIRE(stack->shadowStack().has_value());
    auto const switcher = backendOf(FiberBackend::UContext).prepare(*stack, &unrunMain, nullptr);
    REQUIRE_FALSE(switcher.has_value());
    CHECK(switcher.error() == FiberError::Unsupported);
}

TEST_CASE("FiberBackend.ucontextPrepareRefusesAnyStackUnderAShadowStack")
{
    // prepare() asks the process as well as the stack: a stack its allocator attached no shadow stack to
    // still runs under the process's, which the C library's contexts do not switch.
    if (std::ranges::count(compiledFiberBackends(), FiberBackend::UContext) == 0)
        SKIP("this build has no ucontext backend");
    requireShadowStacks();
    auto memory = SystemVirtualMemory {};
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Off };
    auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
    auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
    REQUIRE(stack.has_value());
    REQUIRE_FALSE(stack->shadowStack().has_value());
    auto const switcher = backendOf(FiberBackend::UContext).prepare(*stack, &unrunMain, nullptr);
    REQUIRE_FALSE(switcher.has_value());
    CHECK(switcher.error() == FiberError::Unsupported);
}

namespace
{

/// A fiber on the Switch backend's bare ABI: it counts its arrivals and switches back, until it arrived
/// @c arrivalsBeforeItReturns times.
struct BareSwitchFiber
{
    SwitchFrame resumer;                  ///< The test's execution, while the fiber runs.
    SwitchFrame fiber;                    ///< The fiber's, while the test runs.
    uint64_t arrivals = 0;                ///< How often the fiber was entered.
    uint64_t arrivalsBeforeItReturns = 0; ///< The arrival on which its main returns.
};

/// The bare fiber's main; a template for the reason checkTheBareSwitchAbi() is one.
/// @param argument Its BareSwitchFiber.
template <FiberBackend Backend>
void bareSwitchFiberMain(void* argument) noexcept
{
    auto& bare = *static_cast<BareSwitchFiber*>(argument);
    while (++bare.arrivals < bare.arrivalsBeforeItReturns)
        isolineFiberSwitch(&bare.fiber, &bare.resumer);
}

/// Starts a bare fiber, switches into it until its main returns, and checks each arrival. A template, so that
/// a build whose host backend is another never names the assembly, which it lacks.
template <FiberBackend Backend>
void checkTheBareSwitchAbi()
{
    static_assert(Backend == FiberBackend::Switch, "the bare ABI is the Switch backend's");
    auto stacks = SystemFiberStacks {};
    auto const stack = stacks.stack(65'536);
    auto bare = BareSwitchFiber { .resumer = {}, .fiber = {}, .arrivals = 0, .arrivalsBeforeItReturns = 3 };
    bare.fiber = SwitchFrame {
        .stackPointer = stack.top(),
        .shadowStackPointer = stack.shadowStack() ? isoline::fiber::initialShadowStackPointer(
                                                        *stack.shadowStack(), ThisPlatform.architecture)
                                                  : 0,
    };
    auto const entry = SwitchEntry { .main = &bareSwitchFiberMain<Backend>,
                                     .argument = &bare,
                                     .fiber = &bare.fiber,
                                     .resumer = &bare.resumer };
    isolineFiberStart(&bare.resumer, &bare.fiber, &entry);
    CHECK(bare.arrivals == 1);
    isolineFiberSwitch(&bare.resumer, &bare.fiber);
    CHECK(bare.arrivals == 2);
    // The third arrival returns from main: isolineFiberMain's last switch comes back here, to the entry's
    // resumer.
    isolineFiberSwitch(&bare.resumer, &bare.fiber);
    CHECK(bare.arrivals == 3);
}

} // namespace

TEST_CASE("FiberBackend.switchAbiRunsTheEntryAndReturnsToItsResumer")
{
    // The assembly alone, as isoline-benchmark-fiber-switch's raw row drives it: SwitchEntry is what a fresh
    // stack runs, its main and then its last switch. Bare switches tell no sanitizer, so a sanitized build
    // skips.
    if constexpr (HostFiberBackend == FiberBackend::Switch
                  && HostFiberSanitizerHooks == FiberSanitizerHooks::Absent)
        checkTheBareSwitchAbi<HostFiberBackend>();
    else
        SKIP("the host's backend is not the Switch backend's assembly, or the build is sanitized");
}
