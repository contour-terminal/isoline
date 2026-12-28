// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstddef>
#include <optional>
#include <variant>
#include <vector>

#include <isoline/dap/Limits.hpp>
#include <isoline/dap/detail/Events.hpp>
#include <isoline/dap/detail/Gate.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/testing/JoiningThread.hpp>

using namespace isoline::dap;
using namespace isoline::dap::detail;
using isoline::debug::Resume;
using isoline::debug::ResumeKind;
using isoline::debug::StopReason;
using isoline::testing::JoiningThread;

namespace
{

/// Counts what the gate asks of the guest.
class CountedSignals final: public IGuestSignals
{
  public:
    std::atomic<int> pauses { 0 };
    std::atomic<int> wakes { 0 };
    std::atomic<int> ends { 0 };

    void requestPause() noexcept override { ++pauses; }
    void wake() noexcept override { ++wakes; }
    void end() noexcept override { ++ends; }
};

/// A gate, and what is on both sides of it.
struct Rig
{
    SteadyWaitClock clock {};
    Events events { Limits {}, clock };
    CountedSignals signals {};
    Gate gate { events, signals };
};

} // namespace

TEST_CASE("dap.Gate: the guest's thread loads, starts, parks at a stop and between turns, and ends", "[dap]")
{
    auto rig = Rig {};
    auto stopped = Resume {};
    auto turns = std::vector<Turn> {};
    // Never looked into: only whether the gate gives it.
    alignas(isoline::debug::PausedGuest) auto place = std::byte {};
    auto* const guest = reinterpret_cast<isoline::debug::PausedGuest*>(&place);
    CHECK(rig.gate.pausedGuest() == nullptr);
    auto thread = JoiningThread { [&] {
        if (rig.gate.awaitLaunch().value().arguments != isoline::json::Value { 7 })
            return;
        rig.events.programLoaded(LoadedProgram {});
        if (rig.gate.awaitStart() == Turn::End)
            return;
        stopped = rig.gate.stopped(StopReason::Breakpoint, guest);
        // Comes to turns until the session has asked for a park, and once more.
        while (rig.signals.wakes == 0)
            turns.assign(1, rig.gate.betweenTurns());
        turns.push_back(rig.gate.betweenTurns());
        rig.gate.guestEnded({ .exitCode = 3 });
    } };
    rig.gate.launch({ .arguments = 7 });
    CHECK(std::holds_alternative<ProgramLoaded>(rig.events.next()));
    rig.gate.start();
    CHECK(std::get<GuestParked>(rig.events.next()).reason == StopReason::Breakpoint);
    CHECK(rig.gate.pausedGuest() == guest);
    // The guest is parked: it needs not be asked.
    rig.gate.askForPark();
    CHECK(rig.signals.pauses == 0);
    rig.gate.release({ .kind = ResumeKind::StepIn, .within = { { 1, 2 } } });
    // It is gone with the release, whether its thread has looked yet or not.
    CHECK(rig.gate.pausedGuest() == nullptr);
    rig.gate.askForPark();
    CHECK(rig.signals.pauses == 1);
    CHECK(rig.signals.wakes == 1);
    CHECK(std::get<GuestParked>(rig.events.next()).reason == std::nullopt);
    rig.gate.release({});
    CHECK(std::get<GuestEnded>(rig.events.next()).how->exitCode == 3);
    thread.join();
    CHECK(stopped.kind == ResumeKind::StepIn);
    CHECK(stopped.within.size() == 1);
    CHECK(turns.back() == Turn::GoOn);
    // Nothing is left to end.
    rig.gate.endGuest();
    rig.gate.askForPark();
    CHECK(rig.signals.pauses == 1);
    CHECK(rig.signals.ends == 0);
}

TEST_CASE("dap.Gate: a session that ends before the guest runs lets its thread go", "[dap]")
{
    auto rig = Rig {};
    auto launch = std::optional<LaunchOrder> { LaunchOrder {} };
    auto start = Turn::GoOn;
    auto thread = JoiningThread { [&] {
        launch = rig.gate.awaitLaunch();
        start = rig.gate.awaitStart();
    } };
    rig.gate.endGuest();
    thread.join();
    CHECK(!launch.has_value());
    CHECK(start == Turn::End);
    // The session is told all the same, and the debugger, which there may not be, is left alone.
    CHECK(!std::get<GuestEnded>(rig.events.next()).how.has_value());
    CHECK(rig.signals.pauses == 0);
}

TEST_CASE("dap.Gate: ending asks for a pause too, without which a guest that stays in guest code runs on",
          "[dap]")
{
    auto rig = Rig {};
    rig.gate.start();
    rig.gate.endGuest();
    CHECK(rig.signals.pauses == 1);
    CHECK(rig.signals.ends == 1);
    // From now on nothing parks. A trap ends its call by itself.
    CHECK(rig.gate.stopped(StopReason::Pause, nullptr).kind == ResumeKind::Terminate);
    CHECK(rig.gate.stopped(StopReason::Breakpoint, nullptr).kind == ResumeKind::Terminate);
    CHECK(rig.gate.stopped(StopReason::Trap, nullptr).kind == ResumeKind::Continue);
    CHECK(rig.gate.betweenTurns() == Turn::End);
}

TEST_CASE("dap.Gate: a parked guest is released to its end", "[dap]")
{
    auto rig = Rig {};
    rig.gate.start();
    auto how = Resume {};
    {
        auto guest = JoiningThread { [&] { how = rig.gate.stopped(StopReason::Breakpoint, nullptr); } };
        static_cast<void>(rig.events.next());
        rig.gate.endGuest();
    }
    CHECK(how.kind == ResumeKind::Terminate);

    auto other = Rig {};
    other.gate.start();
    other.gate.askForPark();
    auto turn = Turn::GoOn;
    {
        auto guest = JoiningThread { [&] { turn = other.gate.betweenTurns(); } };
        static_cast<void>(other.events.next());
        other.gate.endGuest();
    }
    CHECK(turn == Turn::End);
}

TEST_CASE("dap.Gate: a guest that was released and has not gone on yet can be asked and ended", "[dap]")
{
    auto rules = GateRules {};
    rules.start();
    CHECK(!rules.stopped(StopReason::Step).has_value());
    CHECK(!rules.leave().has_value());
    rules.release({ .kind = ResumeKind::Continue });
    CHECK(rules.askForPark() == ParkAsked::Asked);
    CHECK(rules.leave()->kind == ResumeKind::Continue);
    // The wish outlives the release.
    CHECK(!rules.betweenTurns().has_value());
    CHECK(rules.askForPark() == ParkAsked::Needless);
    rules.release({ .kind = ResumeKind::Continue });
    CHECK(rules.beginEnding() == Ran::Yes);
    CHECK(rules.askForPark() == ParkAsked::Needless);
    CHECK(rules.leave()->kind == ResumeKind::Terminate);
}
