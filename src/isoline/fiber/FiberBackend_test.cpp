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
#include <isoline/fiber/FiberStackAllocator.hpp>
#include <isoline/fiber/testing/FakeShadowStackAllocator.hpp>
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
using isoline::fiber::FiberStackConfig;
using isoline::fiber::hostFiberBackend;
using isoline::fiber::LastFiberBackend;
using isoline::fiber::SystemFiberStackAllocator;
using isoline::fiber::testing::FakeShadowStackAllocator;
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
