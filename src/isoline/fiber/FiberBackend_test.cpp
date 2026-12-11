// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>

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

using isoline::fiber::backendOf;
using isoline::fiber::compiledFiberBackends;
using isoline::fiber::Fiber;
using isoline::fiber::FiberBackend;
using isoline::fiber::FiberBackendRow;
using isoline::fiber::FiberBackendTable;
using isoline::fiber::FiberError;
using isoline::fiber::FiberSanitizerHooks;
using isoline::fiber::FiberStackConfig;
using isoline::fiber::HostFiberBackend;
using isoline::fiber::hostFiberBackend;
using isoline::fiber::HostFiberSanitizerHooks;
using isoline::fiber::LastFiberBackend;
using isoline::fiber::SwitchEntry;
using isoline::fiber::SwitchFrame;
using isoline::fiber::SystemFiberStackAllocator;
using isoline::fiber::testing::FakeShadowStackAllocator;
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
    // cmake/IsolineFiberBackend.cmake's rows: the assembly on the POSIX systems of the two architectures it
    // is written for, none elsewhere (until Task 2's rows). The configure decides once per build, so a build
    // for several architectures at once (a macOS universal build: architecture `several`) takes the last row,
    // None, whatever architecture one slice of it is compiled for.
    auto const severalArchitectures = ISOLINE_TEST_SEVERAL_ARCHITECTURES != 0;
    auto const assembly = !severalArchitectures
                          && (ThisPlatform.architecture == Architecture::X64
                              || ThisPlatform.architecture == Architecture::Arm64)
                          && ThisPlatform.system != OperatingSystem::Windows;
    CHECK(hostFiberBackend() == (assembly ? FiberBackend::Switch : FiberBackend::None));
}

TEST_CASE("FiberBackend.noneRefuses")
{
    auto memory = SystemVirtualMemory {};
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Off };
    auto allocator = SystemFiberStackAllocator { memory, shadow };
    auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
    REQUIRE(stack.has_value());
    auto const fiber = Fiber::create(backendOf(FiberBackend::None), std::move(*stack), {});
    REQUIRE_FALSE(fiber.has_value());
    CHECK(fiber.error() == FiberError::Unsupported);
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
