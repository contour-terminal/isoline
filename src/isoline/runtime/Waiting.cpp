// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/Waiting.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/InterruptWake.hpp>

namespace isoline::runtime
{

namespace
{
    /// Whether a parked wait is done: its record left the queue, its store was interrupted, or its deadline
    /// passed on @p clock. What every waiter re-checks after any wake.
    [[nodiscard]] bool parkDone(WaitRecord const& record,
                                MonotonicTime until,
                                Interrupter const& interrupter,
                                MonotonicTime now) noexcept
    {
        return record.state.load(std::memory_order_acquire) != WaitState::Queued
               || interrupter.state() == InterruptState::Interrupted || now >= until;
    }

    /// The time @p duration after @p from, saturating at MonotonicForever.
    [[nodiscard]] MonotonicTime after(MonotonicTime from, std::chrono::nanoseconds duration) noexcept
    {
        return waitDeadline(from, duration.count());
    }
} // namespace

MonotonicTime SteadyClock::now() const noexcept
{
    auto const sinceEpoch = std::chrono::steady_clock::now().time_since_epoch();
    return MonotonicTime { static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(sinceEpoch).count()) };
}

void SteadyClock::waitUntil(std::condition_variable& condition,
                            std::unique_lock<std::mutex>& lock,
                            MonotonicTime deadline) const noexcept
{
    // A deadline steady_clock cannot add to its now() without overflowing is slept toward a day at a time: a
    // parked wait re-checks and sleeps again anyway.
    constexpr auto LongestSleep = uint64_t { 86'400'000'000'000 };
    auto const remaining = deadline.nanoseconds - std::min(deadline.nanoseconds, now().nanoseconds);
    condition.wait_for(lock,
                       std::chrono::nanoseconds { static_cast<int64_t>(std::min(remaining, LongestSleep)) });
}

SteadyClock const& steadyClock() noexcept
{
    static constinit auto const clock = SteadyClock {};
    return clock;
}

ConditionWaiter::ConditionWaiter(IConditionClock const& clock, std::chrono::nanoseconds slice) noexcept:
    _clock { clock }, _slice { slice }
{
    ISOLINE_PRECONDITION(slice.count() > 0);
}

void ConditionWaiter::park(WaitRecord& record, MonotonicTime until, Interrupter const& interrupter) noexcept
{
    auto lock = std::unique_lock { _mutex };
    while (true)
    {
        auto const now = _clock.now();
        if (parkDone(record, until, interrupter, now))
            return;
        _clock.waitUntil(_condition, lock, std::min(until, after(now, _slice)));
    }
}

void ConditionWaiter::unpark(WaitRecord& /*record*/) noexcept
{
    // Taking the lock orders the notify after a parked thread's check or before it: a thread between its
    // check and its sleep holds the lock, so the notify cannot fall between them and be lost.
    {
        auto const lock = std::lock_guard { _mutex };
    }
    _condition.notify_all();
}

ParkWakeWaiter::ParkWakeWaiter(IMonotonicClock const& clock) noexcept: _clock { &clock }
{
}

void ParkWakeWaiter::park(WaitRecord& record, MonotonicTime until, Interrupter const& interrupter) noexcept
{
    auto const anotherParks = _isParked.exchange(true, std::memory_order_acquire);
    ISOLINE_INVARIANT(!anotherParks);
    while (true)
    {
        // Armed before the check: a signal after it changes what block() compares against, so it returns.
        auto const ticket = arm();
        auto const now = _clock->now();
        if (parkDone(record, until, interrupter, now))
            break;
        auto timeout = std::optional<std::chrono::nanoseconds> {};
        if (until != MonotonicForever)
            timeout = std::chrono::nanoseconds { static_cast<int64_t>(std::min<uint64_t>(
                until.nanoseconds - now.nanoseconds, std::numeric_limits<int64_t>::max())) };
        block(ticket, timeout);
    }
    _isParked.store(false, std::memory_order_release);
}

void ParkWakeWaiter::unpark(WaitRecord& /*record*/) noexcept
{
    signal();
}

void ParkWakeWaiter::wake() noexcept
{
    signal();
}

std::expected<std::shared_ptr<ParkWakeWaiter>, ParkWakeError> makeParkWakeWaiter(
    ParkWake wake, IMonotonicClock const& clock, std::span<ParkWakeFactory const> factories) noexcept
{
    auto const factory = std::ranges::find(factories, wake, &ParkWakeFactory::wake);
    if (factory == factories.end())
        return std::unexpected { ParkWakeError::Unavailable };
    return factory->create(clock);
}

SystemWaitEnvironment::SystemWaitEnvironment(std::chrono::nanoseconds waitInterruptSlice) noexcept:
    _sliced { std::in_place, steadyClock(), waitInterruptSlice }
{
}

SystemWaitEnvironment::SystemWaitEnvironment(std::shared_ptr<ParkWakeWaiter> seam) noexcept:
    _sliced {}, _seam { std::move(seam) }
{
}

std::expected<std::unique_ptr<SystemWaitEnvironment>, ParkWakeError> SystemWaitEnvironment::create(
    ParkWake wake, std::span<ParkWakeFactory const> factories) noexcept
{
    auto seam = makeParkWakeWaiter(wake, steadyClock(), factories);
    if (!seam)
        return std::unexpected { seam.error() };
    auto* const environment = new (std::nothrow) SystemWaitEnvironment { std::move(*seam) };
    if (environment == nullptr)
        return std::unexpected { ParkWakeError::HostResources }; // uncovered(bad-alloc)
    return std::unique_ptr<SystemWaitEnvironment> { environment };
}

std::unique_ptr<SystemWaitEnvironment> SystemWaitEnvironment::futexForOneStore(
    std::span<ParkWakeFactory const> factories) noexcept
{
    return create(ParkWake::Futex, factories).value_or(nullptr);
}

IAtomicWaiter& SystemWaitEnvironment::waiter() noexcept
{
    if (_seam != nullptr)
        return *_seam;
    return *_sliced;
}

IMonotonicClock const& SystemWaitEnvironment::clock() const noexcept
{
    return steadyClock();
}

std::shared_ptr<IInterruptWake> SystemWaitEnvironment::interruptWake() const noexcept
{
    return _seam;
}

IWaitEnvironment& systemWaitEnvironment() noexcept
{
    static auto environment = SystemWaitEnvironment { DefaultWaitInterruptSlice };
    return environment;
}

} // namespace isoline::runtime
