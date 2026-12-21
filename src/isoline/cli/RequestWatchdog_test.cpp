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

// A store whose turn holds the loop's thread (a guest spinning in it) stops every other store's deadline for
// as long as the turn lasts: those stores could not run, so the time is not theirs. The holder's own deadline
// runs on, and the others' run again from the turn's end.
TEST_CASE("RequestWatchdog.turnStopsTheOthersDeadlines", "[threading]")
{
    auto clock = core::platform::ManualClock {};
    auto watchdog = RequestWatchdog { clock };
    auto const starved = std::make_shared<Interrupter>();
    auto const spinner = std::make_shared<Interrupter>();
    std::ignore = watchdog.arm(clock.now() + 1s, starved);
    auto const spinnerTicket = watchdog.arm(clock.now() + 1010ms, spinner);
    watchdog.turnStarted(spinnerTicket);
    clock.advance(1020ms);
    CHECK(eventually([&] { return spinner->state() == InterruptState::Interrupted; }));
    std::this_thread::sleep_for(20ms);
    CHECK(starved->state() == InterruptState::Running);
    // The end of another turn than the one running is no end of it: the starved store still waits.
    watchdog.turnEnded(spinnerTicket + 1);
    std::this_thread::sleep_for(20ms);
    CHECK(starved->state() == InterruptState::Running);
    // The turn took 1020 ms: the starved store's deadline moves from 1 s to 2020 ms.
    watchdog.turnEnded(spinnerTicket);
    clock.advance(990ms);
    std::this_thread::sleep_for(20ms);
    CHECK(starved->state() == InterruptState::Running);
    clock.advance(20ms);
    CHECK(eventually([&] { return starved->state() == InterruptState::Interrupted; }));
    CHECK(watchdog.fired() == 2);
}

// A turn shorter than RequestWatchdog::MinimumStall is a store's ordinary share of the loop: it moves no
// deadline, and one that passed during it fires once it ended.
TEST_CASE("RequestWatchdog.shortTurnMovesNoDeadline", "[threading]")
{
    auto clock = core::platform::ManualClock {};
    auto watchdog = RequestWatchdog { clock };
    auto const other = std::make_shared<Interrupter>();
    std::ignore = watchdog.arm(clock.now() + 1s, other);
    auto const turnTicket = watchdog.arm(clock.now() + 10s, std::make_shared<Interrupter>());
    clock.advance(999ms);
    watchdog.turnStarted(turnTicket);
    clock.advance(RequestWatchdog::MinimumStall - 1ms);
    std::this_thread::sleep_for(20ms);
    CHECK(other->state() == InterruptState::Running);
    watchdog.turnEnded(turnTicket);
    CHECK(eventually([&] { return other->state() == InterruptState::Interrupted; }));
}
