// SPDX-License-Identifier: Apache-2.0
#include <core/async/DetachedTask.hpp>
#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/testing/TestLoop.hpp>
#include <core/platform/Clock.hpp>

#include <catch2/catch_test_macros.hpp>

#include <optional>

#include <isoline/wasi/LoopTurn.hpp>

using isoline::wasi::turnOf;

namespace
{

/// What became of a flow.
struct Fate
{
    int resumed = 0; ///< How often it went on behind its wait.
    int freed = 0;   ///< How often its frame was.
};

/// Counts when the frame it is in is freed.
class InFrame
{
  public:
    explicit InFrame(Fate& fate) noexcept: _fate { &fate } {}
    InFrame(InFrame const&) = delete;
    InFrame& operator=(InFrame const&) = delete;
    InFrame(InFrame&&) = delete;
    InFrame& operator=(InFrame&&) = delete;
    ~InFrame() { ++_fate->freed; }

  private:
    Fate* _fate;
};

/// Waits for a turn. Nobody owns it: whoever holds it parked frees it.
core::async::DetachedTask waitDetached(core::net::EventLoop* loop, Fate* fate)
{
    auto const inFrame = InFrame { *fate };
    co_await turnOf(loop);
    ++fate->resumed;
}

} // namespace

TEST_CASE("LoopTurn.aFlowGoesOnInTheNextTurn")
{
    auto clock = core::platform::ManualClock {};
    auto loop = core::net::testing::TestLoop { clock };
    auto fate = Fate {};
    loop.post([&] { waitDetached(&loop, &fate); });
    loop.tick();
    CHECK(fate.resumed == 0);
    loop.tick();
    CHECK(fate.resumed == 1);
    CHECK(fate.freed == 1);
}

TEST_CASE("LoopTurn.aLoopThatEndsFreesTheFlowThatWaits")
{
    auto clock = core::platform::ManualClock {};
    auto loop = std::optional<core::net::testing::TestLoop> {};
    loop.emplace(clock);
    auto fate = Fate {};
    SECTION("asked outside of a turn")
    {
        waitDetached(&*loop, &fate);
    }
    SECTION("asked in a turn")
    {
        loop->post([&] { waitDetached(&*loop, &fate); });
        loop->tick();
    }
    CHECK(fate.freed == 0);
    loop.reset();
    CHECK(fate.freed == 1);
    CHECK(fate.resumed == 0);
}
