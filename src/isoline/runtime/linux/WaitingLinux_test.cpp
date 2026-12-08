// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <ranges>
#include <string_view>
#include <vector>

#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/InterruptWake.hpp>
#include <isoline/runtime/Waiting.hpp>
#include <isoline/runtime/WaitingLinux.hpp>
#include <isoline/runtime/testing/WaitStress.hpp>

using isoline::runtime::DefaultParkSpin;
using isoline::runtime::FutexParkWake;
using isoline::runtime::IAtomicWaiter;
using isoline::runtime::IInterruptWake;
using isoline::runtime::IMonotonicClock;
using isoline::runtime::Interrupter;
using isoline::runtime::IWaitEnvironment;
using isoline::runtime::ParkDeadline;
using isoline::runtime::ParkSpin;
using isoline::runtime::steadyClock;
using isoline::runtime::WaitRecord;
using isoline::runtime::WaitState;

namespace
{

/// How long a test waits for the parked thread before it fails.
constexpr auto Deadline = std::chrono::seconds { 30 };

/// Where a FutexInjection lands its one wake.
enum class WakeWindow : uint8_t
{
    BeforeTicket, ///< In arm(), before it takes its ticket: the window between a check and a later arm().
    BeforeBlock,  ///< In block(), before it waits: the window between the check and the block.
};

/// The real futex row, whose first arm() or block() (by @p window) wakes the record as a notify does, on the
/// parked thread itself: a wake landing deterministically in that window of park(). Nothing else wakes it,
/// and the deadline is MonotonicForever, so a lost wake parks the thread in FUTEX_WAIT with no timeout.
class FutexInjection final: public FutexParkWake
{
  public:
    FutexInjection(WakeWindow window, WaitRecord& record) noexcept:
        FutexParkWake { steadyClock(), DefaultParkSpin }, _window { window }, _record { &record }
    {
    }

  protected:
    [[nodiscard]] uint32_t arm() noexcept override
    {
        if (_window == WakeWindow::BeforeTicket)
            wakeOnce();
        return FutexParkWake::arm();
    }

    void block(uint32_t ticket, std::optional<std::chrono::nanoseconds> timeout) noexcept override
    {
        if (_window == WakeWindow::BeforeBlock)
            wakeOnce();
        FutexParkWake::block(ticket, timeout);
    }

  private:
    /// The first time: marks the record notified and signals, as WaiterTable::notify() does.
    void wakeOnce() noexcept
    {
        if (_woken)
            return;
        _woken = true;
        _record->state.store(WaitState::Notified, std::memory_order_release);
        signal();
    }

    WakeWindow _window;
    WaitRecord* _record;
    bool _woken = false; ///< Only the parked thread reads or writes it.
};

/// Parks @p record on @p row with no deadline on a thread of its own.
/// @return Whether the park returned within Deadline. If it did not, the row is woken again so the thread
///         ends before the test does.
bool parksAndReturns(FutexInjection& row, WaitRecord& record)
{
    auto const interrupter = Interrupter {};
    auto parked = std::async(std::launch::async, [&] { row.park(record, ParkDeadline {}, interrupter); });
    auto const returned = parked.wait_for(Deadline) == std::future_status::ready;
    while (parked.wait_for(std::chrono::milliseconds { 10 }) != std::future_status::ready)
        row.wake();
    return returned;
}

/// The real futex row, counting its blocks: what shows that a stress run reached the blocking path, where
/// FutexParkWake::signal()'s sleeper count decides whether a wake makes FUTEX_WAKE.
class CountingFutex final: public FutexParkWake
{
  public:
    CountingFutex(ParkSpin spin, std::atomic<uint64_t>& blocks) noexcept:
        FutexParkWake { steadyClock(), spin }, _blocks { &blocks }
    {
    }

  protected:
    void block(uint32_t ticket, std::optional<std::chrono::nanoseconds> timeout) noexcept override
    {
        _blocks->fetch_add(1, std::memory_order_relaxed);
        FutexParkWake::block(ticket, timeout);
    }

  private:
    std::atomic<uint64_t>* _blocks;
};

/// One store's environment on a CountingFutex, as SystemWaitEnvironment::futexForOneStore() makes one on the
/// futex row: its waiter is also its interrupt wake.
class CountingFutexEnvironment final: public IWaitEnvironment
{
  public:
    CountingFutexEnvironment(ParkSpin spin, std::atomic<uint64_t>& blocks):
        _futex { std::make_shared<CountingFutex>(spin, blocks) }
    {
    }

    [[nodiscard]] IAtomicWaiter& waiter() noexcept override { return *_futex; }
    [[nodiscard]] IMonotonicClock const& clock() const noexcept override { return steadyClock(); }
    [[nodiscard]] std::shared_ptr<IInterruptWake> interruptWake() const noexcept override { return _futex; }

  private:
    std::shared_ptr<CountingFutex> _futex;
};

} // namespace

TEST_CASE("Wait.futexStressWithAPausingNotifierBlocksAndLosesNoWakeup", "[threading]")
{
    // The futex's own stress rows: the notifier pauses before one notify in two, for 20 to 200 us, so that
    // the agents fall asleep in FUTEX_WAIT, and races their parks in between. The blocks are counted, and a
    // run must block MinimumBlocks times at least: only a sleeping waiter reaches FutexParkWake::signal()'s
    // FUTEX_WAKE, which its sleeper count skips where none sleeps. Without the spin and with it, which a
    // notify within it ends without a block. These rows do not detect a signal() that reads the count before
    // it bumps the word: their waiters are asleep long before a notify. The unpaused spin-0 rows of
    // WaiterTable.stressNotifyRacingWaitLosesNoWakeup, which race a notify with a waiter's entry into
    // FUTEX_WAIT, are the ones that do.
    constexpr auto Agents = std::size_t { 4 };
    constexpr auto MinimumBlocks = uint64_t { 200 };
    struct Row
    {
        std::string_view name;
        std::array<uint32_t, 3> counts;       ///< The notifies' counts, in turn.
        std::array<int64_t, Agents> timeouts; ///< Each agent's timeout, in nanoseconds.
    };
    constexpr auto Many = static_cast<uint32_t>(Agents);
    constexpr auto Rows = std::to_array<Row>({
        { "one at a time, forever", { 1, 1, 1 }, { -1, -1, -1, -1 } },
        { "none, one, then many, timeouts mixed in", { 0, 1, Many }, { -1, 50'000, -1, 1'000 } },
    });
    for (auto const& row: Rows)
        for (auto const spin: { DefaultParkSpin, ParkSpin { .relaxes = 256 } })
        {
            DYNAMIC_SECTION(row.name << ", spin " << spin.relaxes)
            {
                auto blocks = std::atomic<uint64_t> { 0 };
                auto owned = std::vector<std::unique_ptr<CountingFutexEnvironment>> {};
                auto environments = std::vector<IWaitEnvironment*> {};
                for (auto const index: std::views::iota(std::size_t { 0 }, Agents))
                {
                    static_cast<void>(index);
                    owned.push_back(std::make_unique<CountingFutexEnvironment>(spin, blocks));
                    environments.push_back(owned.back().get());
                }
                auto const outcome = isoline::runtime::testing::runWaitStress(
                    environments,
                    isoline::runtime::testing::WaitStressPlan {
                        .counts = row.counts,
                        .timeouts = row.timeouts,
                        .rounds = 500,
                        .pause = { .shortest = std::chrono::microseconds { 20 },
                                   .longest = std::chrono::microseconds { 200 } },
                        .deadline = Deadline,
                    });
                CHECK(outcome.isFinished);
                CHECK(outcome.isWellFormed);
                CHECK(outcome.woken == outcome.notified);
                CHECK(outcome.waitersLeft == 0);
                INFO("blocks: " << blocks.load(std::memory_order_relaxed));
                CHECK(blocks.load(std::memory_order_relaxed) >= MinimumBlocks);
            }
        }
}

TEST_CASE("Wait.futexWakeInEveryWindowOfParkIsNotLost", "[threading]")
{
    // park() arms before its check: a wake before the ticket is seen by the check, and one after it changes
    // the word the block compares against. Were the arm after the check, the BeforeTicket wake would land
    // between them, and FUTEX_WAIT, with no timeout, would never return.
    for (auto const window: { WakeWindow::BeforeTicket, WakeWindow::BeforeBlock })
    {
        DYNAMIC_SECTION((window == WakeWindow::BeforeTicket ? "before the ticket" : "before the block"))
        {
            auto record = WaitRecord {};
            auto row = FutexInjection { window, record };
            record.waiter = &row;
            CHECK(parksAndReturns(row, record));
            CHECK(record.state.load(std::memory_order_acquire) == WaitState::Notified);
        }
    }
}
