// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <thread>

#include "ProcessCpuClock.hpp"

using isoline::differential::ProcessCpuClock;

TEST_CASE("ProcessCpuClock.countsWorkNotWaiting")
{
    // What a threads run's budget is measured on: a thread that works moves it, one that sleeps does not,
    // however long the sleep takes on the wall clock.
    using namespace std::chrono_literals;
    auto const clock = ProcessCpuClock {};
    auto const beforeWork = clock.now();
    auto const workEnd = std::chrono::steady_clock::now() + 50ms;
    while (std::chrono::steady_clock::now() < workEnd)
    {
        // Reading the steady clock until it passes workEnd is the work.
    }
    auto const afterWork = clock.now();
    CHECK(afterWork > beforeWork);
    std::this_thread::sleep_for(300ms);
    CHECK(clock.now() - afterWork < 150ms);
}
