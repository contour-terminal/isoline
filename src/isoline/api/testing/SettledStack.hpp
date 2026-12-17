// SPDX-License-Identifier: Apache-2.0
#pragma once

// A thread whose stack a typed call's lane takes (execution::IStackBounds::settle()) on every system.

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <exception>
#include <functional>

#if defined(__unix__) || defined(__APPLE__)
    #include <pthread.h>
#endif

namespace isoline::api::testing
{

/// Runs @p body, whose assertions may throw, on a thread of its own with a stack of 16 MiB, which every POSIX
/// system settles for good; on the calling thread on Windows, whose every stack is.
inline void onSettledStack(std::function<void()> const& body)
{
#if defined(__unix__) || defined(__APPLE__)
    struct Run
    {
        std::function<void()> const* body;
        std::exception_ptr failed {};
    };
    auto run = Run { .body = &body };
    auto attributes = pthread_attr_t {};
    REQUIRE(::pthread_attr_init(&attributes) == 0);
    REQUIRE(::pthread_attr_setstacksize(&attributes, std::size_t { 16 } << 20U) == 0);
    auto thread = pthread_t {};
    auto const main = [](void* argument) -> void* {
        auto& told = *static_cast<Run*>(argument);
        try
        {
            (*told.body)();
        }
        catch (...)
        {
            told.failed = std::current_exception();
        }
        return nullptr;
    };
    REQUIRE(::pthread_create(&thread, &attributes, main, &run) == 0);
    REQUIRE(::pthread_join(thread, nullptr) == 0);
    ::pthread_attr_destroy(&attributes);
    if (run.failed)
        std::rethrow_exception(run.failed);
#else
    body();
#endif
}

} // namespace isoline::api::testing
