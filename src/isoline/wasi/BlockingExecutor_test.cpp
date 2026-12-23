// SPDX-License-Identifier: Apache-2.0
// Where the WASI host's blocking calls run (the P17b amendment, owner decision 3): a pool the library owns,
// sized by its embedder, or the embedder's own executor in its place.
#include <core/async/IExecutor.hpp>
#include <core/async/Offload.hpp>
#include <core/async/Task.hpp>
#include <core/async/testing/ManualExecutor.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <functional>
#include <optional>
#include <thread>

#include <isoline/wasi/BlockingExecutor.hpp>

using isoline::wasi::BlockingExecutor;
using isoline::wasi::BlockingPool;
using isoline::wasi::DefaultBlockingThreads;
using isoline::wasi::MinimumBlockingThreads;
using isoline::wasi::TooFewBlockingThreads;

namespace
{

/// The longest a test waits for the pool before it fails.
constexpr auto Deadline = std::chrono::seconds { 10 };

/// Where @p blocking runs a call: the thread's id, the call offloaded from @p home, which the test drives.
[[nodiscard]] std::optional<std::thread::id> threadOfACall(core::async::testing::ManualExecutor& home,
                                                           core::async::IExecutor& blocking)
{
    auto ranOn = std::optional<std::thread::id> {};
    auto const call = [](core::async::IExecutor* from,
                         core::async::IExecutor* to,
                         std::optional<std::thread::id>* out) -> core::async::Task<void> {
        *out = co_await core::async::offload(from, to, [] { return std::this_thread::get_id(); });
    };
    auto task = call(&home, &blocking, &ranOn);
    task.handle().resume();
    auto const until = std::chrono::steady_clock::now() + Deadline;
    while (!task.done() && std::chrono::steady_clock::now() < until)
        if (!home.runOne())
            std::this_thread::sleep_for(std::chrono::milliseconds { 1 });
    return ranOn;
}

} // namespace

TEST_CASE("BlockingExecutor.poolRunsBlockingCallsOnItsThreads")
{
    auto made = BlockingExecutor::create(BlockingPool {});
    REQUIRE(made.has_value());
    auto home = core::async::testing::ManualExecutor {};
    auto const ranOn = threadOfACall(home, (*made)->executor());
    REQUIRE(ranOn.has_value());
    CHECK(*ranOn != std::this_thread::get_id());
}

TEST_CASE("BlockingExecutor.defaultPoolRunsBlockingCalls")
{
    auto const pool = BlockingExecutor::defaultPool();
    auto home = core::async::testing::ManualExecutor {};
    auto const ranOn = threadOfACall(home, pool->executor());
    REQUIRE(ranOn.has_value());
    CHECK(*ranOn != std::this_thread::get_id());
}

TEST_CASE("BlockingExecutor.embeddersExecutorReplacesThePool")
{
    auto embedder = core::async::testing::ManualExecutor {};
    auto made = BlockingExecutor::create(std::ref<core::async::IExecutor>(embedder));
    REQUIRE(made.has_value());
    CHECK(&(*made)->executor() == &embedder);
    // Every blocking call is the embedder's to run, on its thread: here the test's.
    auto home = core::async::testing::ManualExecutor {};
    auto ranOn = std::optional<std::thread::id> {};
    auto const call = [](core::async::IExecutor* from,
                         core::async::IExecutor* to,
                         std::optional<std::thread::id>* out) -> core::async::Task<void> {
        *out = co_await core::async::offload(from, to, [] { return std::this_thread::get_id(); });
    };
    auto task = call(&home, &(*made)->executor(), &ranOn);
    task.handle().resume();
    CHECK_FALSE(ranOn.has_value());
    CHECK(embedder.runOne());
    CHECK(home.runOne());
    REQUIRE(ranOn.has_value());
    CHECK(*ranOn == std::this_thread::get_id());
}

TEST_CASE("BlockingExecutor.tooFewThreadsRefused")
{
    // A blocking read of standard input holds a thread for as long as nobody types.
    CHECK(DefaultBlockingThreads >= MinimumBlockingThreads);
    auto const made = BlockingExecutor::create(BlockingPool { .threads = MinimumBlockingThreads - 1 });
    REQUIRE_FALSE(made.has_value());
    CHECK(
        made.error()
        == TooFewBlockingThreads { .given = MinimumBlockingThreads - 1, .minimum = MinimumBlockingThreads });
}

TEST_CASE("BlockingExecutor.finishedPoolRunsCallsOnTheCallersThread")
{
    // A host's end joins its pool and then runs its loop dry: a call a chain makes then runs at once, here.
    auto made = BlockingExecutor::create(BlockingPool {});
    REQUIRE(made.has_value());
    (*made)->finish();
    (*made)->finish(); // idempotent
    auto home = core::async::testing::ManualExecutor {};
    auto const ranOn = threadOfACall(home, (*made)->executor());
    REQUIRE(ranOn.has_value());
    CHECK(*ranOn == std::this_thread::get_id());
}

TEST_CASE("BlockingExecutor.finishWithEmbeddersExecutorDoesNothing")
{
    auto embedder = core::async::testing::ManualExecutor {};
    auto made = BlockingExecutor::create(std::ref<core::async::IExecutor>(embedder));
    REQUIRE(made.has_value());
    (*made)->finish();
    CHECK(&(*made)->executor() == &embedder);
}
