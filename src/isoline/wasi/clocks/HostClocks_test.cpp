// SPDX-License-Identifier: Apache-2.0
#include <core/async/Task.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string_view>
#include <tuple>
#include <variant>

#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/clocks/HostClocks.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>

using namespace isoline::wasi;
namespace api = isoline::component::api;
namespace typed = isoline::component::api::typed;
using isoline::wasi::testing::WasiFixture;

namespace
{

/// Drives @p task, which waits on @p fixture's loop, until it ends: each turn advances the loop's clock by 1
/// ms.
/// @return How many milliseconds it waited.
[[nodiscard]] int waitedMilliseconds(WasiFixture& fixture, core::async::Task<typed::HostResult<void>> task)
{
    task.handle().resume();
    auto waited = 0;
    for ([[maybe_unused]] auto const turn: std::views::iota(0, 1'000))
    {
        std::ignore = fixture.loop().drain();
        if (task.done())
            break;
        fixture.clock().advance(std::chrono::milliseconds { 1 });
        ++waited;
    }
    REQUIRE(task.done());
    CHECK(task.result().has_value());
    return waited;
}

/// Starts @p task on the calling thread; @p done is set when it ends.
[[nodiscard]] core::async::Task<void> track(core::async::Task<void> task, bool* done)
{
    co_await std::move(task);
    *done = true;
}

} // namespace

TEST_CASE("Clocks.monotonicFollowsLoopClock")
{
    auto fixture = WasiFixture {};
    auto const before = clocks::markOf(fixture.loop().clock().now());
    fixture.clock().advance(std::chrono::milliseconds { 5 });
    CHECK(clocks::markOf(fixture.loop().clock().now()) - before == 5'000'000);
}

TEST_CASE("Clocks.waitForSleepsOnTheLoop")
{
    auto fixture = WasiFixture {};
    auto done = false;
    auto const deadline = clocks::markOf(fixture.clock().now()) + 10'000'000;
    fixture.loop().spawn(track(clocks::waitUntil(&fixture.loop(), deadline), &done));
    fixture.loop().drain();
    CHECK_FALSE(done);
    CHECK(fixture.loop().pendingTimers() == 1);
    fixture.clock().advance(std::chrono::milliseconds { 9 });
    fixture.loop().drain();
    CHECK_FALSE(done);
    fixture.clock().advance(std::chrono::milliseconds { 1 });
    fixture.loop().drain();
    CHECK(done);
    CHECK(fixture.loop().pendingTimers() == 0);
}

TEST_CASE("Clocks.pastMarkCompletesAtOnce")
{
    auto fixture = WasiFixture {};
    fixture.clock().advance(std::chrono::seconds { 1 });
    auto done = false;
    fixture.loop().spawn(track(clocks::waitUntil(&fixture.loop(), 1), &done));
    fixture.loop().drain();
    CHECK(done);
}

TEST_CASE("Clocks.systemClockSplit")
{
    using std::chrono::milliseconds;
    auto const before = clocks::instantOf(std::chrono::system_clock::time_point { milliseconds { -1500 } });
    CHECK(before.seconds == -2);
    CHECK(before.nanoseconds == 500'000'000);
    auto const after = clocks::instantOf(std::chrono::system_clock::time_point { milliseconds { 2250 } });
    CHECK(after.seconds == 2);
    CHECK(after.nanoseconds == 250'000'000);
    auto const epoch = clocks::instantOf(std::chrono::system_clock::time_point {});
    CHECK(epoch.seconds == 0);
    CHECK(epoch.nanoseconds == 0);
}

TEST_CASE("Clocks.resolutionIsARow")
{
    CHECK(clocks::clockResolutions().monotonic > 0);
    CHECK(clocks::clockResolutions().system > 0);
}

TEST_CASE("Clocks.timezoneNotDefined")
{
    auto fixture = WasiFixture {};
    auto harness = api::testing::ApiHarness {};
    auto const component = harness.load(isoline::component::runtime::testing::componentOfText(R"((component
  (import "wasi:clocks/timezone@0.3.3" (instance $tz
    (export "to-debug-string" (func (result string))))))
)"));
    auto const host = WasiHost { fixture.services(), WasiLimits {} };
    auto linker = api::Linker { api::ComponentConfig {} };
    REQUIRE(host.define(linker).has_value());
    auto store = harness.store();
    auto const instance = store.instantiate(component, linker);
    REQUIRE_FALSE(instance.has_value());
    CHECK(std::holds_alternative<api::UnsatisfiedImport>(instance.error()));
}

TEST_CASE("Clocks.hostsWaitOnTheLoopAndReadTheWallClock")
{
    auto fixture = WasiFixture {};
    auto harness = api::testing::ApiHarness {};
    auto store = harness.store();
    auto context = api::HostComponentContext { store };
    auto const call = typed::HostCall { context };
    auto monotonic = clocks::HostMonotonicClock { fixture.services() };
    auto const start = clocks::markOf(fixture.clock().now());
    CHECK(waitedMilliseconds(fixture, monotonic.waitUntil(call, start + 3'000'000)) == 3);
    CHECK(waitedMilliseconds(fixture, monotonic.waitFor(call, 2'000'000)) == 2);

    auto system = clocks::HostSystemClock { fixture.services() };
    auto mutableCall = typed::HostCall { context };
    fixture.wallClock().advance(std::chrono::milliseconds { 2'250 });
    auto const expected = clocks::instantOf(fixture.wallClock().now());
    auto const now = system.now(mutableCall);
    REQUIRE(now.has_value());
    CHECK(now->seconds == expected.seconds);
    CHECK(now->nanoseconds == expected.nanoseconds);
    auto const resolution = system.getResolution(mutableCall);
    REQUIRE(resolution.has_value());
    CHECK(*resolution == clocks::clockResolutions().system);
}
