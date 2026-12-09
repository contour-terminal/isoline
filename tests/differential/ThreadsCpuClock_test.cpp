// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <thread>

#include "ThreadsCpuClock.hpp"

using isoline::differential::ThreadsCpuClock;

namespace
{

/// Works until the calling thread has run @p duration more of CPU time: reading its clock is the work.
void workFor(std::chrono::milliseconds duration)
{
    auto const cpu = isoline::differential::currentThreadCpu();
    if (cpu == nullptr)
        return;
    auto const end = cpu->read() + duration;
    while (cpu->read() < end)
    {
    }
}

} // namespace

TEST_CASE("ThreadsCpuClock.countsItsThreadsWorkAlone")
{
    // What a threads run's budget is measured on: the work of the threads it enlisted, and nothing else - not
    // another thread's work, however much, and not an enlisted thread's waiting.
    using namespace std::chrono_literals;
    REQUIRE(isoline::differential::currentThreadCpu() != nullptr);
    auto clock = ThreadsCpuClock {};
    auto const epoch = clock.now();
    std::thread { [] { workFor(200ms); } }.join();
    CHECK(clock.now() - epoch < 50ms);

    std::thread { [&] {
        auto const enlisted = clock.enlist();
        workFor(100ms);
        std::this_thread::sleep_for(300ms);
    } }.join();
    auto const afterOne = clock.now();
    CHECK(afterOne - epoch >= 100ms);
    CHECK(afterOne - epoch < 200ms);

    // What a thread ran while enlisted keeps counting once it withdrew and ended.
    std::thread { [] { workFor(200ms); } }.join();
    CHECK(clock.now() - afterOne < 50ms);
    CHECK(clock.now() >= afterOne);
}
