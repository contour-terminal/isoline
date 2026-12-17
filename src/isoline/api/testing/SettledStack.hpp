// SPDX-License-Identifier: Apache-2.0
#pragma once

// A thread whose stack a typed call's lane takes (execution::IStackBounds::settle()) on every system.

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <exception>
#include <functional>

#include <isoline/runtime/testing/SmallStackThread.hpp>

namespace isoline::api::testing
{

/// Runs @p body, whose assertions may throw, on a thread of its own with a stack of 16 MiB, which every
/// system settles for good; the calling thread waits for it.
inline void onSettledStack(std::function<void()> const& body)
{
    auto failed = std::exception_ptr {};
    auto const ran = runtime::testing::runOnSmallStack(std::size_t { 16 } << 20U, [&] {
        try
        {
            body();
        }
        catch (...)
        {
            failed = std::current_exception();
        }
    });
    REQUIRE(ran.has_value());
    if (failed)
        std::rethrow_exception(failed);
}

} // namespace isoline::api::testing
