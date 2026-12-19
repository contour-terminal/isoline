// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/WaiterTable.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>

#include <isoline/meta/Check.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Waiting.hpp>

namespace isoline::runtime
{

namespace
{
    /// Whether the bytes at @p address hold @p expected: one sequentially consistent load of its width.
    [[nodiscard]] bool holds(std::byte const* address, ExpectedValue expected) noexcept
    {
        if (expected.widthBytes == 8)
            return atomicLoad<uint64_t>(address) == expected.value;
        return atomicLoad<uint32_t>(address) == static_cast<uint32_t>(expected.value);
    }
} // namespace

WaiterTable::WaiterTable(std::byte const* base) noexcept: _base { base }, _stripes {}
{
}

std::size_t WaiterTable::stripeOf(uint64_t address) noexcept
{
    // Fibonacci hashing of the 4-byte word: neighbouring words fall in different stripes. Results need only
    // an index below StripeCount, as every wait and notify on an address takes the same one; the spread
    // decides how often unrelated addresses share a lock, not what a wait returns.
    constexpr auto Multiplier = uint64_t { 0x9E37'79B9'7F4A'7C15 };
    constexpr auto StripeBits = 6;
    static_assert(StripeCount == std::size_t { 1 } << StripeBits);
    return static_cast<std::size_t>(((address >> 2) * Multiplier) >> (64 - StripeBits));
}

void WaiterTable::enqueue(Stripe& stripe, WaitRecord& record) noexcept
{
    record.previous = stripe.tail;
    record.next = nullptr;
    if (stripe.tail != nullptr)
        stripe.tail->next = &record;
    else
        stripe.head = &record;
    stripe.tail = &record;
}

void WaiterTable::unlink(Stripe& stripe, WaitRecord& record) noexcept
{
    if (record.previous != nullptr)
        record.previous->next = record.next;
    else
        stripe.head = record.next;
    if (record.next != nullptr)
        record.next->previous = record.previous;
    else
        stripe.tail = record.previous;
    record.previous = nullptr;
    record.next = nullptr;
    _waiters.fetch_sub(1, std::memory_order_acq_rel);
}

std::expected<WaitOutcome, Trap> WaiterTable::wait(uint64_t address,
                                                   ExpectedValue expected,
                                                   int64_t timeoutNanoseconds,
                                                   WaitContext const& context) noexcept
{
    ISOLINE_PRECONDITION((expected.widthBytes == 4 || expected.widthBytes == 8)
                         && address % expected.widthBytes == 0);
    auto const deadline = parkDeadline(context.clock, timeoutNanoseconds);
    auto& stripe = _stripes[stripeOf(address)];
    auto record = WaitRecord { .address = address, .waiter = &context.waiter };
    auto lock = std::unique_lock { stripe.lock };
    if (context.interrupter.state() == InterruptState::Interrupted)
        return trap(TrapCode::Interrupted);
    if (!holds(_base + address, expected))
        return WaitOutcome::NotEqual;
    // A deadline already passed (a timeout of 0) times out on the compare alone: it never queues, so it
    // is no waiter for the limit to refuse.
    if (deadline.until <= deadline.readAt)
        return WaitOutcome::TimedOut;
    // Admitted by a compare-exchange, never by an increment taken back: a refused agent's transient count
    // would refuse another agent, of a store with a higher limit, that the queued records leave room for.
    auto queued = _waiters.load(std::memory_order_acquire);
    do
    {
        if (queued >= context.maxWaiters)
            return trap(TrapCode::WaiterLimitExceeded);
    } while (!_waiters.compare_exchange_weak(
        queued, queued + 1, std::memory_order_acq_rel, std::memory_order_acquire));
    enqueue(stripe, record);
    lock.unlock();

    // A notify between the unlock and the park has already set Waking, and may have set Notified too: either
    // way park() returns at once.
    context.waiter.park(record, deadline, context.interrupter);

    // A notified wait is decided without the lock (D7 step 6): Notified is the notify's last touch of the
    // record, so nothing reads it once the wait returns. Any other state takes the lock once more. Queued
    // (timed out, or interrupted) leaves the list under it, so that a notify racing the timeout either
    // dequeued the record first, and counted it, or finds it gone. Waking means a notify is still waking
    // the record under the lock, which it holds until it set Notified: taking the lock waits that out.
    auto state = record.state.load(std::memory_order_acquire);
    if (state != WaitState::Notified)
    {
        auto const relock = std::lock_guard { stripe.lock };
        state = record.state.load(std::memory_order_acquire);
        if (state == WaitState::Queued)
        {
            unlink(stripe, record);
            // Nothing reads it again, the record ending with this call: the store keeps WaitRecord::state's
            // invariant that a record off its stripe's list is not Queued.
            record.state.store(WaitState::Removed, std::memory_order_release);
        }
    }
    // A park that never parked, or gave the wait up, decides alone: its record is off the list by now.
    switch (record.parkEnd)
    {
        case ParkEnd::Returned: break;
        case ParkEnd::Refused: return trap(TrapCode::WaitNotAllowed);
        case ParkEnd::Abandoned: return trap(TrapCode::HostTrap);
    }
    // The interrupt first, even over a notify that counted the record.
    if (context.interrupter.state() == InterruptState::Interrupted)
        return trap(TrapCode::Interrupted);
    if (state == WaitState::Notified)
        return WaitOutcome::Woken;
    return WaitOutcome::TimedOut;
}

uint32_t WaiterTable::notify(uint64_t address, uint32_t count) noexcept
{
    auto& stripe = _stripes[stripeOf(address)];
    auto const lock = std::lock_guard { stripe.lock };
    auto woken = uint32_t { 0 };
    auto* record = stripe.head;
    while (record != nullptr && woken < count)
    {
        auto* const next = record->next;
        if (record->address == address)
        {
            unlink(stripe, *record);
            // Waking while the record is read, Notified once it is not: a woken wait returns as soon as it
            // reads Notified, without the lock, so that store is the notify's last touch of the record (or
            // of its waiter, which may end with the wait's store). A wait that wakes earlier reads Waking,
            // and waits for the lock, which this holds until then.
            record->state.store(WaitState::Waking, std::memory_order_release);
            record->waiter->unpark(*record);
            record->state.store(WaitState::Notified, std::memory_order_release);
            ++woken;
        }
        record = next;
    }
    return woken;
}

} // namespace isoline::runtime
