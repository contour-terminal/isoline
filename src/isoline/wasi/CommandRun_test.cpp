// SPDX-License-Identifier: Apache-2.0
// What a wasi:cli/command run ends in (P14a D10), as the CLI and the C API read it: the exit status of
// `run`'s result, an exit the guest asked for, a trap, a host failure;
// and who is asked between the turns of its drive.
#include <core/async/Task.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>

#include <isoline/component/Features.hpp>
#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/CallError.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/wasi/CommandRun.hpp>
#include <isoline/wasi/DriveHook.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>

namespace api = isoline::component::api;
using isoline::component::api::ComponentCallError;
using isoline::component::api::ComponentCallFailure;
using isoline::wasi::CommandEnd;
using isoline::wasi::CommandOutcome;
using isoline::wasi::commandOutcomeOf;
using isoline::wasi::driveCall;
using isoline::wasi::DriveState;
using isoline::wasi::ExitRequest;
using isoline::wasi::failedCommandOutcome;
using isoline::wasi::IDriveHook;
using isoline::wasi::returnedCommandOutcome;
using isoline::wasi::Turn;

namespace
{

/// Counts how often it is asked, and ends the guest once it let it go on a given number of times.
class CountingHook final: public IDriveHook
{
  public:
    /// @param goesOn How often the guest goes on; none: always.
    explicit CountingHook(std::optional<int> goesOn = std::nullopt) noexcept: _goesOn { goesOn } {}

    [[nodiscard]] Turn betweenTurns() override
    {
        ++_asked;
        return _goesOn && _asked > *_goesOn ? Turn::End : Turn::GoOn;
    }

    /// @return How often it was asked.
    [[nodiscard]] int asked() const noexcept { return _asked; }

  private:
    std::optional<int> _goesOn;
    int _asked = 0;
};

/// The gated features the guests here use: a stackful lift, and `thread.yield`.
[[nodiscard]] api::ComponentConfig guestConfig()
{
    using enum isoline::component::ComponentFeature;
    return api::ComponentConfig {
        .features =
            isoline::component::ComponentFeatureSet::wasi03().with(MoreAsyncBuiltins).with(StackfulAsync)
    };
}

/// How often yielder() yields: more often than the drive goes on without a turn of the loop.
constexpr auto Yields = 200;

/// A command that yields Yields times, never waiting for the host, and returns `err`.
[[nodiscard]] std::string yielder()
{
    return std::format(R"((component
  (core func $yield (canon thread.yield))
  (core func $return (canon task.return (result (result))))
  (core module $m
    (import "" "yield" (func $yield (result i32)))
    (import "" "return" (func $return (param i32)))
    (func (export "run") (local $left i32)
      (local.set $left (i32.const {}))
      (loop $more
        (drop (call $yield))
        (br_if $more (local.tee $left (i32.sub (local.get $left) (i32.const 1)))))
      (call $return (i32.const 1))))
  (core instance $i (instantiate $m (with "" (instance
    (export "yield" (func $yield))
    (export "return" (func $return))))))
  (func $run async (result (result)) (canon lift (core func $i "run") async))
  (instance $run-instance (export "run" (func $run)))
  (export "wasi:cli/run@0.3.2" (instance $run-instance))))",
                       Yields);
}

/// A command that yields for ever, and never waits for the host.
constexpr auto Spinner = std::string_view { R"((component
  (core func $yield (canon thread.yield))
  (core module $m
    (import "" "yield" (func $yield (result i32)))
    (func (export "run") (loop $more (drop (call $yield)) (br $more))))
  (core instance $i (instantiate $m (with "" (instance (export "yield" (func $yield))))))
  (core func $return (canon task.return (result (result))))
  (func $run async (result (result)) (canon lift (core func $i "run") async))
  (instance $run-instance (export "run" (func $run)))
  (export "wasi:cli/run@0.3.2" (instance $run-instance))))" };

/// A command that waits for the host for three milliseconds, and returns `ok`.
constexpr auto Sleeper = std::string_view { R"((component
  (import "wasi:clocks/monotonic-clock@0.3.2" (instance $clock
    (export "wait-for" (func async (param "how-long" u64)))))
  (alias export $clock "wait-for" (func $wait-for))
  (core func $wait-for-l (canon lower (func $wait-for)))
  (core func $return (canon task.return (result (result))))
  (core module $m
    (import "" "wait-for" (func $wait-for (param i64)))
    (import "" "return" (func $return (param i32)))
    (func (export "run")
      (call $wait-for (i64.const 3000000))
      (call $return (i32.const 0))))
  (core instance $i (instantiate $m (with "" (instance
    (export "wait-for" (func $wait-for-l))
    (export "return" (func $return))))))
  (func $run async (result (result)) (canon lift (core func $i "run") async))
  (instance $run-instance (export "run" (func $run)))
  (export "wasi:cli/run@0.3.2" (instance $run-instance))))" };

/// How a command was driven, and what that makes its outcome.
struct Driven
{
    DriveState state = DriveState::Resolved; ///< How the drive ended.
    api::PendingState call {};               ///< What the call was then.
    CommandOutcome outcome {};               ///< The outcome of both.
};

/// Prepares what is to happen on the loop while a command is driven.
using Preparation = std::function<void(isoline::wasi::testing::WasiFixture&, api::ComponentStore&)>;

/// Drives the `run` of the component @p text to its end, asking @p turns; the loop's clock advances by a
/// millisecond whenever the loop has nothing to do.
/// @param prepare Called before the drive begins; none: nothing is to happen.
[[nodiscard]] Driven drivenCommand(std::string_view text, IDriveHook* turns, Preparation const& prepare = {})
{
    auto fixture = isoline::wasi::testing::WasiFixture {};
    auto const host = isoline::wasi::WasiHost { fixture.services(), isoline::wasi::WasiLimits {} };
    auto harness = api::testing::ApiHarness {};
    auto const config = guestConfig();
    auto const component = harness.load(isoline::component::runtime::testing::componentOfText(text), config);
    auto linker = api::Linker { config };
    REQUIRE(host.define(linker).has_value());
    auto store = api::ComponentStore { harness.engine, harness.allocator, config };
    auto instance = api::testing::instanceOf(store.instantiate(component, linker));
    auto const run = api::testing::lookup(instance, isoline::wasi::CommandRunExport);
    REQUIRE(run.has_value());
    auto arguments = instance.argumentsFor(*run);
    REQUIRE(arguments.has_value());
    auto const built = arguments->finish();
    REQUIRE(built.has_value());
    auto pending = store.callAsync(*run, *built);
    REQUIRE(pending.has_value());

    if (prepare)
        prepare(fixture, store);
    auto drive = driveCall(&fixture.loop(), &store, &*pending, turns);
    drive.handle().resume();
    for ([[maybe_unused]] auto const turn: std::views::iota(0, 1'000))
    {
        std::ignore = fixture.loop().drain();
        if (drive.done())
            break;
        fixture.clock().advance(std::chrono::milliseconds { 1 });
    }
    REQUIRE(drive.done());
    auto const end = drive.result();
    auto const state = pending->state();
    return Driven { .state = end.state,
                    .call = state,
                    .outcome = commandOutcomeOf(end, *pending, std::nullopt) };
}

} // namespace

TEST_CASE("CommandRun.resultCaseIsTheExitStatus")
{
    // `ok` is 0, `err` is 1, and a case past them (none in WIT) is 1 too.
    CHECK(returnedCommandOutcome(0) == CommandOutcome { .end = CommandEnd::Returned, .exitCode = 0 });
    CHECK(returnedCommandOutcome(1) == CommandOutcome { .end = CommandEnd::Returned, .exitCode = 1 });
    CHECK(returnedCommandOutcome(7) == CommandOutcome { .end = CommandEnd::Returned, .exitCode = 1 });
}

TEST_CASE("CommandRun.exitAskedForWinsOverTheFailure")
{
    auto const trapped = ComponentCallError { .failure = ComponentCallFailure::Trap, .detail = {} };
    auto const outcome = failedCommandOutcome(trapped, ExitRequest { .code = 3 });
    CHECK(outcome.end == CommandEnd::ExitRequested);
    CHECK(outcome.exitCode == 3);
    CHECK_FALSE(outcome.failure.has_value());
}

TEST_CASE("CommandRun.trapsAndInterruptsAreTrapped")
{
    for (auto const failure: { ComponentCallFailure::Trap, ComponentCallFailure::Interrupted })
    {
        auto const error = ComponentCallError { .failure = failure, .detail = {} };
        auto const outcome = failedCommandOutcome(error, std::nullopt);
        CHECK(outcome.end == CommandEnd::Trapped);
        CHECK(outcome.failure == error);
    }
}

TEST_CASE("CommandRun.anyOtherFailureIsTheHosts")
{
    auto const error = ComponentCallError { .failure = ComponentCallFailure::HostFailure, .detail = {} };
    auto const outcome = failedCommandOutcome(error, std::nullopt);
    CHECK(outcome.end == CommandEnd::HostFailure);
    CHECK(outcome.failure == error);
}

TEST_CASE("CommandRun.withoutAHookTheCallIsDrivenToItsEnd")
{
    auto const yielded = drivenCommand(yielder(), nullptr);
    CHECK(yielded.state == DriveState::Resolved);
    CHECK(yielded.outcome == CommandOutcome { .end = CommandEnd::Returned, .exitCode = 1 });
    auto const slept = drivenCommand(Sleeper, nullptr);
    CHECK(slept.state == DriveState::Resolved);
    CHECK(slept.outcome == CommandOutcome { .end = CommandEnd::Returned, .exitCode = 0 });
}

TEST_CASE("CommandRun.aHookThatLetsTheGuestGoOnIsAskedBeforeEachTurn")
{
    auto ofYielder = CountingHook {};
    auto const yielded = drivenCommand(yielder(), &ofYielder);
    CHECK(yielded.state == DriveState::Resolved);
    CHECK(yielded.outcome == CommandOutcome { .end = CommandEnd::Returned, .exitCode = 1 });
    // Each yield ends a turn.
    CHECK(ofYielder.asked() >= Yields);
    auto ofSleeper = CountingHook {};
    auto const slept = drivenCommand(Sleeper, &ofSleeper);
    CHECK(slept.state == DriveState::Resolved);
    CHECK(slept.outcome == CommandOutcome { .end = CommandEnd::Returned, .exitCode = 0 });
    // While it slept, too.
    CHECK(ofSleeper.asked() > 2);
}

TEST_CASE("CommandRun.aGuestThatIsAlwaysReadyDoesNotStarveTheLoop")
{
    // What is to end the guest happens on the loop. The hook ends a drive that gives the loop no turn.
    constexpr auto Bound = 10'000;
    struct Row
    {
        std::string_view name;
        Preparation prepare; ///< Has the loop interrupt the guest.
    };
    for (auto const &row:
         { Row { .name = "posted",
                 .prepare =
                     [](auto& fixture, auto& store) {
                         fixture.loop().post(
                             [interrupter = store.interrupter()] { interrupter->interrupt(); });
                     } },
           Row { .name = "due", .prepare = [](auto& fixture, auto& store) {
                    auto const interrupt = [](core::net::EventLoop* loop,
                                              core::platform::SteadyTimePoint deadline,
                                              std::shared_ptr<isoline::api::Interrupter> interrupter)
                        -> core::async::Task<void> {
                        co_await loop->sleepUntil(deadline);
                        interrupter->interrupt();
                    };
                    auto const deadline = fixture.clock().now() + std::chrono::milliseconds { 1 };
                    fixture.loop().spawn(interrupt(&fixture.loop(), deadline, store.interrupter()));
                    // It waits for the deadline, which comes before the guest runs.
                    std::ignore = fixture.loop().drain();
                    fixture.clock().advance(std::chrono::milliseconds { 1 });
                } } })
    {
        CAPTURE(row.name);
        auto hook = CountingHook { Bound };
        auto const driven = drivenCommand(Spinner, &hook, row.prepare);
        CHECK(driven.state == DriveState::Failed);
        CHECK(driven.outcome.end == CommandEnd::Trapped);
        CHECK(hook.asked() < Bound / 10);
    }
}

TEST_CASE("CommandRun.aGuestThatWaitsForTheHostDoesNotSpin")
{
    auto hook = CountingHook {};
    auto askedBefore = 0;
    auto const slept = drivenCommand(Sleeper, &hook, [&](auto& fixture, auto& /*store*/) {
        fixture.loop().post([&] { askedBefore = hook.asked(); });
    });
    CHECK(slept.state == DriveState::Resolved);
    // The first wait is zero, so the store is looked at once more before the loop has a turn.
    CHECK(askedBefore <= 2);
    // The waits grow from there to a millisecond: a drive that spins would ask far more often.
    CHECK(hook.asked() < 50);
}

TEST_CASE("CommandRun.aHookEndsTheGuestBeforeItsNextTurn")
{
    // At once, between two yields, after the loop had a turn, and while the host is awaited.
    struct Row
    {
        std::string guest; ///< The component.
        int goesOn;        ///< How often the hook lets it go on.
    };
    for (auto const& [guest, goesOn]: { Row { yielder(), 0 },
                                        Row { yielder(), 5 },
                                        Row { yielder(), 100 },
                                        Row { std::string { Sleeper }, 3 } })
    {
        CAPTURE(goesOn);
        auto hook = CountingHook { goesOn };
        auto const driven = drivenCommand(guest, &hook);
        CHECK(driven.state == DriveState::Stopped);
        CHECK(driven.call == api::PendingState::Running);
        CHECK(driven.outcome == CommandOutcome { .end = CommandEnd::Stopped });
        CHECK(hook.asked() == goesOn + 1);
    }
}
