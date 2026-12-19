// SPDX-License-Identifier: Apache-2.0
// The system's alternate signal stack on a thread of the test's own: what it installs, it reads back, and a
// refusal is the system's error number.
#include <catch2/catch_test_macros.hpp>

#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <tuple>

#include <unistd.h>

#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/AuxiliaryVector.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/FakeAuxiliaryVector.hpp>

using isoline::platform::AlternateStackSetting;
using isoline::platform::AlternateStackState;
using isoline::platform::StackArea;

TEST_CASE("AlternateStack.systemReadsWhatItInstalls")
{
    // On a thread of its own, whatever stack a sanitizer gave it is set aside first and put back after.
    auto memory = isoline::platform::SystemVirtualMemory {};
    auto const bytes = uint64_t { 64 } << 10;
    auto region = memory.reserve(bytes);
    REQUIRE(region.has_value());
    REQUIRE(memory.protect(*region, isoline::platform::Protection::ReadWrite).has_value());
    auto thread = std::thread { [&] {
        auto const stacks = isoline::platform::makeSystemAlternateStack();
        auto const saved = stacks->current();
        REQUIRE(stacks->disable().has_value());
        CHECK(stacks->query() == AlternateStackState::None);
        CHECK(stacks->current() == AlternateStackSetting {});
        CHECK(stacks->minimumBytes() > 0);
        auto const setting =
            AlternateStackSetting { .area = StackArea { .base = region->base, .bytes = bytes } };
        REQUIRE(stacks->install(setting).has_value());
        CHECK(stacks->query() == AlternateStackState::Installed);
        CHECK(stacks->current() == setting);
        // Smaller than the system's minimum: refused with its error number, the stack left as it was.
        auto const refused =
            stacks->install(AlternateStackSetting { .area = StackArea { .base = region->base, .bytes = 1 } });
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error() == ENOMEM);
        CHECK(stacks->current() == setting);
        REQUIRE(stacks->disable().has_value());
        if (saved != AlternateStackSetting {})
            CHECK(stacks->install(saved).has_value());
    } };
    thread.join();
    CHECK(memory.release(*region).has_value());
}

TEST_CASE("AlternateStack.minimumIsTheLargerOfTheLibrarysAndTheKernels")
{
    // The C library's MINSIGSTKSZ is a constant on musl; the kernel's AT_MINSIGSTKSZ grows with the
    // processor's register state. The minimum is whichever is larger.
    auto auxiliaryVector = isoline::platform::testing::FakeAuxiliaryVector {};
    auto const library = isoline::platform::makeAlternateStack(auxiliaryVector)->minimumBytes();
    auto const constant = static_cast<uint64_t>(MINSIGSTKSZ);
    CHECK(library >= constant);
    auxiliaryVector.minimumSignalStack = library + 40'000;
    CHECK(isoline::platform::makeAlternateStack(auxiliaryVector)->minimumBytes() == library + 40'000);
    auxiliaryVector.minimumSignalStack = 1;
    CHECK(isoline::platform::makeAlternateStack(auxiliaryVector)->minimumBytes() == library);
    // The system's own: at least what the system reports where it reports one (glibc's sysconf, which
    // reads AT_MINSIGSTKSZ itself).
    auto const system = isoline::platform::makeSystemAlternateStack()->minimumBytes();
    // Its other entries read without failing too (0 where the kernel passes none).
    std::ignore = isoline::platform::makeSystemAuxiliaryVector()->hardwareCapabilities();
    std::ignore = isoline::platform::makeSystemAuxiliaryVector()->hardwareCapabilities2();
    CHECK(system >= isoline::platform::makeSystemAuxiliaryVector()->minimumSignalStackBytes());
#ifdef _SC_MINSIGSTKSZ
    auto const reported = static_cast<uint64_t>(sysconf(_SC_MINSIGSTKSZ));
    CHECK(system >= reported);
#endif
}
