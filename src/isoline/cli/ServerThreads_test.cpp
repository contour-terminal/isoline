// SPDX-License-Identifier: Apache-2.0
// A stuck thread and the end of the process under it are testing/StuckServer.cpp's, in a process of its own.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>

#include <atomic>
#include <exception>
#include <functional>
#include <latch>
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
    CHECK_THROWS_MATCHES(
        std::rethrow_exception(end.failure), std::runtime_error, Catch::Matchers::Message("broken"));
}
