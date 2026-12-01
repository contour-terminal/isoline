// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>

#include <isoline/runtime/testing/ThreadCpuTime.hpp>

using isoline::runtime::testing::threadCpuTicks;

namespace
{

/// The ticks the calling thread runs while it works for @p wall of wall-clock time.
[[nodiscard]] uint64_t ticksWorking(std::chrono::milliseconds wall)
{
    auto sink = std::atomic<uint64_t> { 0 };
    auto const before = threadCpuTicks();
    auto const until = std::chrono::steady_clock::now() + wall;
    while (std::chrono::steady_clock::now() < until)
        sink.fetch_add(1, std::memory_order_relaxed);
    return threadCpuTicks() - before;
}

/// The ticks the calling thread runs while it sleeps for @p wall.
[[nodiscard]] uint64_t ticksSleeping(std::chrono::milliseconds wall)
{
    auto const before = threadCpuTicks();
    std::this_thread::sleep_for(wall);
    return threadCpuTicks() - before;
}

} // namespace

TEST_CASE("ThreadCpuTime.countsWorkAndNotWaiting")
{
    // The same wall-clock stretch, spent working and spent asleep: the clock moves for the work, and moves
    // less for the sleep than for the work, the time the thread did not run left out as a loaded machine's
    // waits for a CPU are.
    constexpr auto Stretch = std::chrono::milliseconds { 200 };
    auto const working = ticksWorking(Stretch);
    auto const sleeping = ticksSleeping(Stretch);
    INFO("working " << working << " ticks, sleeping " << sleeping << " ticks");
    CHECK(working > 0);
    CHECK(sleeping < working);
}

TEST_CASE("ThreadCpuTime.isTheCallingThreads")
{
    // Another thread's work is not the calling one's: while it works, the calling thread waits for it and
    // its clock moves less than the other's.
    auto other = uint64_t { 0 };
    auto const before = threadCpuTicks();
    auto worker = std::thread { [&] { other = ticksWorking(std::chrono::milliseconds { 200 }); } };
    worker.join();
    auto const own = threadCpuTicks() - before;
    INFO("own " << own << " ticks, the other thread's " << other << " ticks");
    CHECK(own < other);
}
