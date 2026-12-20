// SPDX-License-Identifier: Apache-2.0
// The store's thread is the loop's (Task 17 ruling): a thread that drives a store while the loop runs
// elsewhere is told apart from the loop's own thread, and from a thread that drives a loop running nowhere.

#include <core/net/PlatformLoop.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <optional>
#include <thread>

#include <isoline/testing/JoiningThread.hpp>
#include <isoline/wasi/StoreThread.hpp>

using namespace isoline::wasi;

namespace
{

/// How long a phase of the test may take before it gives up, failing.
constexpr auto PhaseDeadline = std::chrono::seconds { 30 };

/// The test's phases, which the loop's callback and the test thread pass between them.
enum class Phase : uint8_t
{
    Starting,  ///< The loop has not run the callback yet.
    InsideRan, ///< The callback asked on the loop's thread, and waits for the test thread.
    Asked,     ///< The test thread asked from outside: the callback stops the loop.
};

/// Waits until @p phase is @p wanted, or the deadline passed.
/// @return Whether it is.
[[nodiscard]] bool waitFor(std::atomic<Phase> const& phase, Phase wanted)
{
    auto const deadline = std::chrono::steady_clock::now() + PhaseDeadline;
    while (phase.load() != wanted)
    {
        if (std::chrono::steady_clock::now() > deadline)
            return false;
        std::this_thread::yield();
    }
    return true;
}

} // namespace

TEST_CASE("StoreThread.loopThreadOnly", "[threading]")
{
    auto loop = core::net::PlatformLoop {};
    // Not running: the thread that drives the store drives the loop too.
    CHECK(storeThreadOf(loop) == StoreThread::LoopThread);
    auto phase = std::atomic<Phase> { Phase::Starting };
    auto inside = std::optional<StoreThread> {};
    loop.post([&] {
        inside = storeThreadOf(loop);
        phase.store(Phase::InsideRan);
        // Bounded: the test thread fails the case rather than leave the loop here.
        static_cast<void>(waitFor(phase, Phase::Asked));
        loop.stop();
    });
    auto runner = isoline::testing::JoiningThread { [&loop] { loop.run(); } };
    auto const ran = waitFor(phase, Phase::InsideRan);
    auto const outside = storeThreadOf(loop);
    phase.store(Phase::Asked);
    runner.join();
    REQUIRE(ran);
    CHECK(inside == StoreThread::LoopThread);
    CHECK(outside == StoreThread::OffLoopThread);
    CHECK(storeThreadOf(loop) == StoreThread::LoopThread);
}
