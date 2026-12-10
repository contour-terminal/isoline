// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/Waiting.hpp>

#include <algorithm>
#include <atomic>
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

#if defined(__x86_64__) || defined(_M_X64)
    #include <immintrin.h>
#elifdef _M_ARM64
    #include <intrin.h>
#endif

#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/InterruptWake.hpp>

namespace isoline::runtime
{

namespace
{
    /// Whether a parked wait is over without asking its clock: its record left the queue (a notify is
    /// waking it, or woke it), or its store was interrupted. What every waiter checks first after any wake,
    /// so that a notified wait reads no clock.
    [[nodiscard]] bool parkEnded(WaitRecord const& record, Interrupter const& interrupter) noexcept
    {
        return record.state.load(std::memory_order_acquire) != WaitState::Queued
               || interrupter.state() == InterruptState::Interrupted;
    }

    /// The CPU's hint that it spins on a value another core writes: it yields the pipeline to the core's
    /// sibling thread and saves power, where the CPU has one; a compiler barrier otherwise.
    void spinPause() noexcept
    {
#if defined(__x86_64__) || defined(_M_X64)
        _mm_pause();
#elifdef __aarch64__
        // isb, not yield: yield retires at once on most cores, isb stalls for a few dozen cycles.
        __asm__ __volatile__("isb" ::: "memory");
#elifdef _M_ARM64
        __isb(_ARM64_BARRIER_SY);
#else
        std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
    }

    /// The time @p duration after @p from, saturating at MonotonicForever.
    [[nodiscard]] MonotonicTime after(MonotonicTime from, std::chrono::nanoseconds duration) noexcept
    {
        return waitDeadline(from, duration.count());
    }

    /// What is left of a park's deadline, at each check of its spin or its block. The clock is read only for
    /// a finite deadline, and not at the first check: the deadline's own reading stands in for it there, so
    /// that a wait notified before it spins or blocks reads its clock at most once (parkDeadline()).
    class RemainingTime
    {
      public:
        RemainingTime(ParkDeadline const& deadline, IMonotonicClock const& clock) noexcept:
            _deadline { deadline }, _clock { clock }, _reading { deadline.readAt }
        {
        }

        /// The time left now.
        /// @return None for a deadline that never passes; 0 once it passed.
        [[nodiscard]] std::optional<std::chrono::nanoseconds> next() noexcept
        {
            if (!_deadline.isFinite())
                return std::nullopt;
            auto const now = _reading ? *_reading : _clock.now();
            _reading.reset();
            if (now >= _deadline.until)
                return std::chrono::nanoseconds { 0 };
            return std::chrono::nanoseconds { static_cast<int64_t>(std::min<uint64_t>(
                _deadline.until.nanoseconds - now.nanoseconds, std::numeric_limits<int64_t>::max())) };
        }

      private:
        ParkDeadline const& _deadline;
        IMonotonicClock const& _clock;
        std::optional<MonotonicTime> _reading; ///< The reading the next check uses instead of the clock.
    };
} // namespace

ParkDeadline parkDeadline(IMonotonicClock const& clock, int64_t timeoutNanoseconds) noexcept
{
    // A wait that never times out has no deadline to measure, so it reads no clock (D7's timeouts).
    if (timeoutNanoseconds < 0)
        return ParkDeadline {};
    auto const now = clock.now();
    return ParkDeadline { .until = waitDeadline(now, timeoutNanoseconds), .readAt = now };
}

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

void ConditionWaiter::park(WaitRecord& record,
                           ParkDeadline const& deadline,
                           Interrupter const& interrupter) noexcept
{
    // Every slice is measured from a fresh reading, a deadline or none: the slices are what let an interrupt
    // end the wait without a wake seam.
    auto lock = std::unique_lock { _mutex };
    while (!parkEnded(record, interrupter))
    {
        auto const now = _clock.now();
        if (now >= deadline.until)
            return;
        _clock.waitUntil(_condition, lock, std::min(deadline.until, after(now, _slice)));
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

ParkWakeWaiter::ParkWakeWaiter(IMonotonicClock const& clock, ParkSpin spin) noexcept:
    _clock { &clock }, _spin { spin }
{
}

void ParkWakeWaiter::park(WaitRecord& record,
                          ParkDeadline const& deadline,
                          Interrupter const& interrupter) noexcept
{
    auto const anotherParks = _isParked.exchange(true, std::memory_order_acquire);
    ISOLINE_INVARIANT(!anotherParks);
    auto remaining = RemainingTime { deadline, *_clock };
    // Spins first: a notify that lands within it wakes the wait without a block, and with no wake to make
    // (FutexParkWake::signal() skips FUTEX_WAKE where nothing sleeps). The seam is not touched, and the clock
    // only for a finite deadline, at every ParkSpinClockStride-th step.
    auto hasEnded = false;
    for (auto const step: std::views::iota(uint32_t { 0 }, _spin.relaxes))
    {
        hasEnded = parkEnded(record, interrupter)
                   || (step % ParkSpinClockStride == 0 && remaining.next() == std::chrono::nanoseconds { 0 });
        if (hasEnded)
            break;
        relax();
    }
    while (!hasEnded)
    {
        // Armed before the check: a signal after it changes what block() compares against, so it returns.
        auto const ticket = arm();
        if (parkEnded(record, interrupter))
            break;
        auto const timeout = remaining.next();
        if (timeout == std::chrono::nanoseconds { 0 })
            break;
        block(ticket, timeout);
    }
    _isParked.store(false, std::memory_order_release);
}

void ParkWakeWaiter::relax() noexcept
{
    spinPause();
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
    ParkWake wake,
    IMonotonicClock const& clock,
    ParkSpin spin,
    std::span<ParkWakeFactory const> factories) noexcept
{
    auto const factory = std::ranges::find(factories, wake, &ParkWakeFactory::wake);
    if (factory == factories.end())
        return std::unexpected { ParkWakeError::Unavailable };
    return factory->create(clock, spin);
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
    ParkWake wake, ParkSpin spin, std::span<ParkWakeFactory const> factories) noexcept
{
    auto seam = makeParkWakeWaiter(wake, steadyClock(), spin, factories);
    if (!seam)
        return std::unexpected { seam.error() };
    auto* const environment = new (std::nothrow) SystemWaitEnvironment { std::move(*seam) };
    if (environment == nullptr)
        return std::unexpected { ParkWakeError::HostResources }; // uncovered(bad-alloc)
    return std::unique_ptr<SystemWaitEnvironment> { environment };
}

std::unique_ptr<SystemWaitEnvironment> SystemWaitEnvironment::futexForOneStore(
    ParkSpin spin, std::span<ParkWakeFactory const> factories) noexcept
{
    return create(ParkWake::Futex, spin, factories).value_or(nullptr);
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
