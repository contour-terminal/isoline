// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ThisPlatform.hpp>

using isoline::platform::AlternateStackState;
using isoline::platform::OperatingSystem;
using isoline::platform::ThisPlatform;

TEST_CASE("AlternateStack.systemRowMatchesThePlatform")
{
    // Windows has no alternate signal stacks (AlternateStackNone.cpp); every POSIX row has them, with a
    // minimum the system reports.
    auto const stacks = isoline::platform::makeSystemAlternateStack();
    auto const windows = ThisPlatform.system == OperatingSystem::Windows;
    CHECK((stacks->query() == AlternateStackState::NotNeeded) == windows);
    CHECK((stacks->minimumBytes() == 0) == windows);
}
