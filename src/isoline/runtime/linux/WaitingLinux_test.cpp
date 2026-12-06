// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <optional>

#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Waiting.hpp>
#include <isoline/runtime/WaitingLinux.hpp>

using isoline::runtime::FutexParkWake;
using isoline::runtime::Interrupter;
using isoline::runtime::MonotonicForever;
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
        FutexParkWake { steadyClock() }, _window { window }, _record { &record }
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
    auto parked = std::async(std::launch::async, [&] { row.park(record, MonotonicForever, interrupter); });
    auto const returned = parked.wait_for(Deadline) == std::future_status::ready;
    while (parked.wait_for(std::chrono::milliseconds { 10 }) != std::future_status::ready)
        row.wake();
    return returned;
}

} // namespace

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
