// SPDX-License-Identifier: Apache-2.0
// What the tool needs of core-cpp and core-cpp does not promise: a verb is a coroutine that
// EventLoop::blockOn() drives, and a debug session's guest is loaded and driven by a call from it that does
// not return before the guest ends, so by a blockOn() of the same loop within the verb's. Each case is one
// thing such a call does (cli/ComponentRun.cpp).
#include <core/async/ResumeOn.hpp>
#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>

#include <chrono>
#include <concepts>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <isoline/cli/ToolRuntime.hpp>

using core::async::Task;
using core::net::EventLoop;
using isoline::cli::ToolRuntime;

namespace
{

constexpr auto Moment = std::chrono::milliseconds { 1 };

/// What happened, in order.
using Journal = std::vector<std::string>;

/// Awaits the loop @p turns times, as the drive of a component does between two turns of its store.
Task<int> takeTurns(EventLoop* loop, int turns)
{
    auto taken = 0;
    while (taken < turns)
    {
        co_await loop->delay(Moment);
        ++taken;
    }
    co_return taken;
}

/// A verb that has been resumed from the loop before, calls @p body as a plain function, and awaits the loop
/// again after it.
template <std::invocable Body>
Task<void> verb(EventLoop* loop, Body body)
{
    co_await loop->delay(Moment);
    body();
    co_await loop->delay(Moment);
}

/// Runs @p body within a verb of @p runtime.
template <std::invocable Body>
void withinAVerb(ToolRuntime& runtime, Body body)
{
    runtime.run(verb(&runtime.loop(), std::move(body)));
}

} // namespace

TEST_CASE("NestedLoop.aCallWithinAVerbDrivesTheLoopToItsEnd")
{
    auto runtime = ToolRuntime {};
    auto turns = std::vector<int> {};
    // Twice, as loading a guest and driving it are two calls.
    withinAVerb(runtime, [&] {
        turns.push_back(runtime.loop().blockOn(takeTurns(&runtime.loop(), 3)));
        turns.push_back(runtime.loop().blockOn(takeTurns(&runtime.loop(), 5)));
    });
    CHECK(turns == std::vector { 3, 5 });
    // The loop is as good as before.
    CHECK(runtime.run(takeTurns(&runtime.loop(), 2)) == 2);
}

TEST_CASE("NestedLoop.aCallThatNeverWaitsEndsToo")
{
    auto runtime = ToolRuntime {};
    auto turns = std::optional<int> {};
    withinAVerb(runtime, [&] { turns = runtime.loop().blockOn(takeTurns(&runtime.loop(), 0)); });
    CHECK(turns == 0);
}

TEST_CASE("NestedLoop.blockingWorkComesBackToIt")
{
    // Every file the WASI host opens leaves the loop for the blocking executor and comes back.
    auto runtime = ToolRuntime {};
    auto const there = [](ToolRuntime* tool) -> Task<std::vector<std::thread::id>> {
        auto threads = std::vector { std::this_thread::get_id() };
        co_await core::async::ResumeOn { tool->blocking() };
        threads.push_back(std::this_thread::get_id());
        co_await core::async::ResumeOn { tool->home() };
        threads.push_back(std::this_thread::get_id());
        co_return threads;
    };
    auto threads = std::vector<std::thread::id> {};
    withinAVerb(runtime, [&] { threads = runtime.loop().blockOn(there(&runtime)); });
    REQUIRE(threads.size() == 3);
    CHECK(threads[0] == std::this_thread::get_id());
    CHECK(threads[1] != threads[0]);
    CHECK(threads[2] == threads[0]);
}

TEST_CASE("NestedLoop.whatWasSpawnedGoesOnMeanwhile")
{
    // The pumps of the guest's streams are flows of the loop beside the verb: one from before the call and
    // one spawned within it both go on, and the call may wait for them.
    auto runtime = ToolRuntime {};
    auto& loop = runtime.loop();
    auto journal = Journal {};
    auto const pump = [](EventLoop* on, Journal* into, std::string name) -> Task<void> {
        co_await on->delay(Moment);
        into->push_back(std::move(name));
    };
    auto const waitFor = [](EventLoop* on, Journal const* until, std::size_t entries) -> Task<void> {
        while (until->size() < entries)
            co_await on->delay(Moment);
    };
    loop.spawn(pump(&loop, &journal, "before"));
    withinAVerb(runtime, [&] {
        loop.spawn(pump(&loop, &journal, "within"));
        loop.blockOn(waitFor(&loop, &journal, 2));
        journal.emplace_back("returned");
    });
    REQUIRE(journal.size() == 3);
    CHECK(journal.back() == "returned");
}

TEST_CASE("NestedLoop.anotherThreadReachesIt")
{
    // The session's thread posts to the loop while the guest's call drives it.
    auto runtime = ToolRuntime {};
    auto& loop = runtime.loop();
    auto isReached = false;
    auto const waitUntil = [](EventLoop* on, bool const* reached) -> Task<void> {
        while (!*reached)
            co_await on->delay(Moment);
    };
    withinAVerb(runtime, [&] {
        auto other = std::thread { [&] { loop.post([&isReached] { isReached = true; }); } };
        loop.blockOn(waitUntil(&loop, &isReached));
        other.join();
    });
    CHECK(isReached);
}

TEST_CASE("NestedLoop.whatItThrowsReachesTheVerb")
{
    auto runtime = ToolRuntime {};
    auto& loop = runtime.loop();
    auto const fails = [](EventLoop* on) -> Task<void> {
        co_await on->delay(Moment);
        throw std::runtime_error { "broken" };
    };
    withinAVerb(runtime, [&] {
        CHECK_THROWS_MATCHES(
            loop.blockOn(fails(&loop)), std::runtime_error, Catch::Matchers::Message("broken"));
        CHECK(loop.blockOn(takeTurns(&loop, 2)) == 2);
    });
    CHECK(runtime.run(takeTurns(&loop, 2)) == 2);
}
