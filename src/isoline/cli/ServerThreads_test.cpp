// SPDX-License-Identifier: Apache-2.0
// The end of the process under a stuck thread is testing/StuckServer.cpp's, in a process of its own.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>

#include <atomic>
#include <chrono>
#include <exception>
#include <functional>
#include <latch>
#include <memory>
#include <stdexcept>
#include <thread>

#include <isoline/cli/ServerThreads.hpp>

using isoline::cli::runServerJobs;
using isoline::cli::ServerJobs;
using isoline::cli::ServerThreadsEnd;

TEST_CASE("ServerThreads.eachJobHasAThreadAndTheGuestTheCallers")
{
    auto reader = std::thread::id {};
    auto server = std::thread::id {};
    auto guest = std::thread::id {};
    // Each waits for the others: they run at the same time, or this never returns.
    auto together = std::latch { 3 };
    auto const job = [&together](std::thread::id& where) {
        return [&together, &where] {
            where = std::this_thread::get_id();
            together.arrive_and_wait();
        };
    };
    auto ends = std::atomic<int> { 0 };
    auto const end = runServerJobs(ServerJobs {
        .read = job(reader), .serve = job(server), .run = job(guest), .end = [&ends] { ++ends; } });
    CHECK(end.threads == ServerThreadsEnd::Joined);
    CHECK(end.failure == nullptr);
    CHECK(guest == std::this_thread::get_id());
    CHECK(reader != guest);
    CHECK(server != guest);
    CHECK(reader != server);
    CHECK(ends == 0);
}

TEST_CASE("ServerThreads.aJobThatThrowsEndsTheOthers")
{
    auto over = std::atomic<bool> { false };
    auto const waits = std::function<void()> { [&over] { over.wait(false); } };
    auto const throws = std::function<void()> { [] { throw std::runtime_error { "broken" }; } };
    auto jobs = ServerJobs { .read = waits, .serve = waits, .run = waits, .end = [&over] {
                                over = true;
                                over.notify_all();
                            } };
    SECTION("the reader")
    {
        jobs.read = throws;
    }
    SECTION("the server")
    {
        jobs.serve = throws;
    }
    SECTION("the guest")
    {
        jobs.run = throws;
    }
    auto const end = runServerJobs(jobs);
    CHECK(end.threads == ServerThreadsEnd::Joined);
    REQUIRE(end.failure != nullptr);
    // A call that never returns, in the macro itself, would leave the rest of it unreachable.
    auto const rethrow = [&end] {
        std::rethrow_exception(end.failure);
    };
    CHECK_THROWS_MATCHES(rethrow(), std::runtime_error, Catch::Matchers::Message("broken"));
}

TEST_CASE("ServerThreads.aStuckThreadIsLeftWithWhatItUses")
{
    auto isReleased = std::make_shared<std::atomic<bool>>(false);
    auto const leftBehind = std::weak_ptr { isReleased };
    auto const end = runServerJobs(ServerJobs { .read =
                                                    [isReleased] {
                                                        // Nothing that the server's end does wakes it.
                                                        isReleased->wait(false);
                                                    },
                                                .serve = [] {},
                                                .run = [] {},
                                                .end = [] {} },
                                   std::chrono::milliseconds { 20 });
    CHECK(end.threads == ServerThreadsEnd::Stuck);
    CHECK(end.failure == nullptr);
    // The thread keeps the jobs, and lets them go when it is over.
    *isReleased = true;
    isReleased->notify_all();
    isReleased.reset();
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds { 60 };
    while (!leftBehind.expired() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds { 1 });
    CHECK(leftBehind.expired());
}
