// SPDX-License-Identifier: Apache-2.0
// `serve`'s per-request deadline (P14b D9, Task 16): a joined std::thread that interrupts a store at its
// deadline, read against an injected clock.
#include <core/platform/Clock.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <memory>
#include <optional>
#include <thread>

#include <isoline/cli/RequestWatchdog.hpp>
#include <isoline/runtime/Interrupt.hpp>

using isoline::cli::RequestWatchdog;
using isoline::runtime::Interrupter;
using isoline::runtime::InterruptState;
using namespace std::chrono_literals;

namespace
{

/// Waits, at most two seconds of real time, until @p done holds.
template <typename Predicate>
[[nodiscard]] bool eventually(Predicate done)
{
    auto const until = std::chrono::steady_clock::now() + 2s;
    while (!done())
    {
        if (std::chrono::steady_clock::now() >= until)
            return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

} // namespace

TEST_CASE("RequestWatchdog.interruptsAtTheDeadline", "[threading]")
{
    auto clock = core::platform::ManualClock {};
    auto watchdog = RequestWatchdog { clock };
    auto const due = std::make_shared<Interrupter>();
    auto const disarmed = std::make_shared<Interrupter>();
    auto const dueTicket = watchdog.arm(clock.now() + 1s, due);
    auto const disarmedTicket = watchdog.arm(clock.now() + 1s, disarmed);
    CHECK(dueTicket != disarmedTicket);
    CHECK(watchdog.armed() == 2);
    std::this_thread::sleep_for(20ms);
    CHECK(due->state() == InterruptState::Running);
    watchdog.disarm(disarmedTicket);
    clock.advance(1s);
    CHECK(eventually([&] { return due->state() == InterruptState::Interrupted; }));
    CHECK(watchdog.fired() == 1);
    CHECK(watchdog.armed() == 0);
    CHECK(disarmed->state() == InterruptState::Running);
}

TEST_CASE("RequestWatchdog.joinsOnDestruction", "[threading]")
{
    auto clock = core::platform::ManualClock {};
    auto const pending = std::make_shared<Interrupter>();
    {
        auto watchdog = RequestWatchdog { clock };
        std::ignore = watchdog.arm(clock.now() + 1s, pending);
        std::ignore = watchdog.arm(clock.now() + 2s, std::make_shared<Interrupter>());
    }
    // Joined: the deadline passing after the watchdog is gone interrupts nothing.
    clock.advance(10s);
    std::this_thread::sleep_for(20ms);
    CHECK(pending->state() == InterruptState::Running);
    CHECK(pending.use_count() == 1);
}
