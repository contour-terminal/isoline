// SPDX-License-Identifier: Apache-2.0
// The gate a WASI host's end closes on the work of its embedder's executor (detail/Wasi.hpp): the end waits
// for the work in progress, takes the work not run yet, and leaves the embedder's later run or deletion
// nothing.
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <latch>
#include <optional>
#include <thread>
#include <vector>

#include <isoline/c/detail/Wasi.hpp>
#include <isoline/testing/JoiningThread.hpp>

using isoline::c::detail::BlockingGate;
using isoline::testing::JoiningThread;

namespace
{

/// Work that names no coroutine: the gate keeps and hands it back, and the test never resumes it.
[[nodiscard]] auto noWork() -> core::async::ParkedWork
{
    return core::async::ParkedWork {};
}

} // namespace

TEST_CASE("BlockingGate.closeWaitsForWorkInProgress", "[c-api][wasi][threading]")
{
    auto gate = BlockingGate {};
    auto running = noWork();
    auto unrun = noWork();
    auto const runningTicket = gate.admit(running);
    auto const unrunTicket = gate.admit(unrun);
    REQUIRE(runningTicket.has_value());
    REQUIRE(unrunTicket.has_value());

    // The embedder's thread enters its work and stays inside it until released.
    auto entered = std::latch { 1 };
    auto release = std::latch { 1 };
    auto isEntered = std::atomic<bool> { false };
    auto isClosed = std::atomic<bool> { false };
    auto taken = std::size_t { 0 };
    {
        auto const embedder = JoiningThread { [&] {
            auto parked = gate.enter(*runningTicket);
            isEntered = parked.has_value();
            entered.count_down();
            release.wait();
            if (parked.has_value())
                gate.leave();
        } };
        entered.wait();
        auto const host = JoiningThread { [&] {
            taken = gate.close().size();
            isClosed = true;
        } };
        std::this_thread::sleep_for(std::chrono::milliseconds { 50 });
        CHECK_FALSE(isClosed.load()); // the host's end waits for the work in progress
        release.count_down();
    } // both joined: the work left, and the close returned
    CHECK(isEntered.load());
    CHECK(isClosed.load());
    CHECK(taken == 1); // the work the embedder had not run, for the host to run

    // The embedder's later run, or its letting go, of the work the host took finds nothing.
    CHECK_FALSE(gate.enter(*unrunTicket).has_value());
    CHECK_FALSE(gate.discard(*unrunTicket).has_value());
    // And the closed gate keeps no new work: its submitter runs it at once.
    auto late = noWork();
    CHECK_FALSE(gate.admit(late).has_value());
}

TEST_CASE("BlockingGate.discardLetsWorkGoWhileOpen", "[c-api][wasi]")
{
    auto gate = BlockingGate {};
    auto work = noWork();
    auto const ticket = gate.admit(work);
    REQUIRE(ticket.has_value());
    CHECK(gate.discard(*ticket).has_value());
    CHECK_FALSE(gate.enter(*ticket).has_value()); // let go of: nothing left to run
    CHECK(gate.close().empty());
}
