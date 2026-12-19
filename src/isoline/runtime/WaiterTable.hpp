// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>

#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Waiting.hpp>

namespace isoline::runtime
{

/// The wait queues of one shared memory (D7): 64 stripes, each a lock and an intrusive FIFO list of the
/// records parked on the addresses that hash to it. Records live on the waiting threads' stacks, so a wait
/// allocates nothing; and FIFO order within one address is what the threads proposal requires of notify.
///
/// Thread-safe: wait() and notify() may be called from any thread at once, by any store sharing the memory,
/// and by the host. Every record a wait queued has left its list before the wait returns, so the table may be
/// destroyed once no wait is running.
class WaiterTable
{
  public:
    /// The stripes, each with a lock of its own.
    static constexpr std::size_t StripeCount = 64;

    /// The queues of the memory whose bytes begin at @p base.
    /// @param base The memory's base, which never moves (a shared memory's); what a wait reads its value at.
    explicit WaiterTable(std::byte const* base) noexcept;

    WaiterTable(WaiterTable const&) = delete;
    WaiterTable(WaiterTable&&) = delete;
    WaiterTable& operator=(WaiterTable const&) = delete;
    WaiterTable& operator=(WaiterTable&&) = delete;
    ~WaiterTable() = default;

    /// Steps 4 to 6 of D7, after the executor's bounds, alignment and sharing checks, its poll and its wait
    /// policy. The deadline is read off the clock before the lock, and not at all for a negative timeout
    /// (parkDeadline()). Under the stripe's lock: an interrupted store traps without parking; the value is
    /// loaded sequentially consistent and compared; the waiter limit is checked; the record is queued. Then
    /// the lock drops and the thread parks (IAtomicWaiter::park()). The outcome is decided the interrupt
    /// first: an interrupted wait leaves the list, if still in it, and traps, even when a notify woke it too.
    /// A wait a notify finished with (WaitState::Notified) decides without the lock, so it takes it once;
    /// any other takes it again, to leave the list or to wait for the notify still waking it. A park that
    /// could not park or gave the wait up (WaitRecord::parkEnd) decides before the interrupt, once the record
    /// left the list.
    ///
    /// Precondition (checked): @p expected is 4 or 8 bytes wide and @p address a multiple of that.
    /// @param address The effective address, within the memory's length.
    /// @param expected The value it expects, and how wide.
    /// @param timeoutNanoseconds The timeout; negative waits forever, and 0 still compares first.
    /// @param context The store's waiter, clock, interrupter and the memory's waiter limit.
    /// @return Woken, NotEqual or TimedOut; or the trap: Interrupted, WaiterLimitExceeded when
    ///         context.maxWaiters records are queued on the memory already, WaitNotAllowed when the waiter
    ///         could not park (ParkEnd::Refused), or HostTrap when it gave the wait up (ParkEnd::Abandoned).
    [[nodiscard]] std::expected<WaitOutcome, Trap> wait(uint64_t address,
                                                        ExpectedValue expected,
                                                        int64_t timeoutNanoseconds,
                                                        WaitContext const& context) noexcept;

    /// Wakes up to @p count records waiting on @p address, in the order they were queued, each through its
    /// own record's waiter, which returns before the stripe's lock drops.
    /// @param address The effective address.
    /// @param count The most to wake.
    /// @return How many it woke.
    [[nodiscard]] uint32_t notify(uint64_t address, uint32_t count) noexcept;

    /// The records queued now, on every address.
    /// @return Their number.
    [[nodiscard]] uint32_t waiters() const noexcept { return _waiters.load(std::memory_order_acquire); }

    /// The stripe @p address hashes to.
    /// @param address An effective address.
    /// @return An index below StripeCount.
    [[nodiscard]] static std::size_t stripeOf(uint64_t address) noexcept;

  private:
    /// One lock and the FIFO list of the records it guards. Not padded to a cache line: MSVC warns of the
    /// padding (C4324), and whether neighbouring stripes contend is a question for the benchmarks.
    struct Stripe
    {
        std::mutex lock;
        WaitRecord* head = nullptr; ///< The record queued first.
        WaitRecord* tail = nullptr; ///< The record queued last.
    };

    /// Appends @p record to @p stripe's list; under its lock.
    static void enqueue(Stripe& stripe, WaitRecord& record) noexcept;

    /// Takes @p record out of @p stripe's list; under its lock.
    void unlink(Stripe& stripe, WaitRecord& record) noexcept;

    std::byte const* _base;
    std::array<Stripe, StripeCount> _stripes;
    std::atomic<uint32_t> _waiters { 0 }; ///< The records queued, on every stripe.
};

} // namespace isoline::runtime
