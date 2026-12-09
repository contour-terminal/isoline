// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>

#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/InterruptWake.hpp>
#include <isoline/runtime/Waiting.hpp>

namespace isoline::runtime::testing
{

/// A clock that moves only when a test advances it: virtual time, so a deadline passes exactly when the test
/// says. Tests only.
class ManualClock final: public IMonotonicClock
{
  public:
    /// A clock reading @p start.
    /// @param start Its first reading.
    explicit ManualClock(MonotonicTime start = {}) noexcept: _now { start.nanoseconds } {}

    [[nodiscard]] MonotonicTime now() const noexcept override
    {
        return MonotonicTime { _now.load(std::memory_order_acquire) };
    }

    /// Moves the clock on by @p nanoseconds.
    /// @param nanoseconds How far.
    void advance(uint64_t nanoseconds) noexcept { _now.fetch_add(nanoseconds, std::memory_order_acq_rel); }

  private:
    std::atomic<uint64_t> _now;
};

/// A waiter on a ManualClock: it parks on a condition variable with no timeout of its own, and the clock's
/// owner wakes it whenever virtual time moves (ManualWaitEnvironment::advance()). It counts its parks and
/// unparks. Tests only.
class ManualWaiter final: public IAtomicWaiter
{
  public:
    /// A waiter measuring deadlines on @p clock.
    /// @param clock Referenced; it must outlive the waiter.
    explicit ManualWaiter(IMonotonicClock const& clock) noexcept: _clock { clock } {}

    void park(WaitRecord& record,
              ParkDeadline const& deadline,
              Interrupter const& interrupter) noexcept override
    {
        _parks.fetch_add(1, std::memory_order_acq_rel);
        _parks.notify_all();
        auto lock = std::unique_lock { _mutex };
        while (record.state.load(std::memory_order_acquire) == WaitState::Queued
               && interrupter.state() == InterruptState::Running && _clock.now() < deadline.until)
            _condition.wait(lock);
    }

    void unpark(WaitRecord& /*record*/) noexcept override
    {
        _unparks.fetch_add(1, std::memory_order_acq_rel);
        wakeAll();
    }

    /// Wakes every thread parked on it, to re-check: what moving the clock or interrupting does.
    void wakeAll() noexcept
    {
        {
            auto const lock = std::lock_guard { _mutex };
        }
        _condition.notify_all();
    }

    /// The parks begun.
    /// @return Their number.
    [[nodiscard]] uint32_t parks() const noexcept { return _parks.load(std::memory_order_acquire); }

    /// Blocks until @p count parks have begun, as parks() counts them: on the count itself, not by yielding,
    /// so that the thread to park need not share the CPU with a waiting test to get there.
    /// @param count The parks to wait for.
    void awaitParks(uint32_t count) const noexcept
    {
        for (auto parks = _parks.load(std::memory_order_acquire); parks < count;
             parks = _parks.load(std::memory_order_acquire))
            _parks.wait(parks, std::memory_order_acquire);
    }

    /// The unparks a notify called.
    /// @return Their number.
    [[nodiscard]] uint32_t unparks() const noexcept { return _unparks.load(std::memory_order_acquire); }

  private:
    IMonotonicClock const& _clock;
    std::mutex _mutex;
    std::condition_variable _condition;
    std::atomic<uint32_t> _parks { 0 };
    std::atomic<uint32_t> _unparks { 0 };
};

/// A ManualClock paired with a ManualWaiter, so that moving the clock wakes the waiter; its interrupt wake
/// wakes the waiter too, as a seam would. Tests only.
class ManualWaitEnvironment final: public IWaitEnvironment
{
  public:
    /// An environment starting at @p start.
    /// @param start The clock's first reading.
    explicit ManualWaitEnvironment(MonotonicTime start = {}):
        _clock { start }, _waiter { _clock }, _wake { std::make_shared<Wake>(_waiter) }
    {
    }

    ManualWaitEnvironment(ManualWaitEnvironment const&) = delete;
    ManualWaitEnvironment(ManualWaitEnvironment&&) = delete;
    ManualWaitEnvironment& operator=(ManualWaitEnvironment const&) = delete;
    ManualWaitEnvironment& operator=(ManualWaitEnvironment&&) = delete;
    ~ManualWaitEnvironment() override = default;

    [[nodiscard]] IAtomicWaiter& waiter() noexcept override { return _waiter; }
    [[nodiscard]] IMonotonicClock const& clock() const noexcept override { return _clock; }
    [[nodiscard]] std::shared_ptr<IInterruptWake> interruptWake() const noexcept override { return _wake; }

    /// The waiter, for its counts.
    /// @return It.
    [[nodiscard]] ManualWaiter& manualWaiter() noexcept { return _waiter; }

    /// Moves virtual time on by @p nanoseconds and wakes the parked threads to re-check their deadlines.
    /// @param nanoseconds How far.
    void advance(uint64_t nanoseconds) noexcept
    {
        _clock.advance(nanoseconds);
        _waiter.wakeAll();
    }

  private:
    /// Wakes the waiter on an interrupt. It references the waiter, so the environment must outlive every
    /// interrupt; the tests' do.
    class Wake final: public IInterruptWake
    {
      public:
        explicit Wake(ManualWaiter& waiter) noexcept: _waiter { &waiter } {}
        void wake() noexcept override { _waiter->wakeAll(); }

      private:
        ManualWaiter* _waiter;
    };

    ManualClock _clock;
    ManualWaiter _waiter;
    std::shared_ptr<Wake> _wake;
};

/// A clock a ConditionWaiter can sleep on, in virtual time: each sleep moves the clock to its deadline (one
/// slice elapses), then sleeps a short real while, so that a notify or a re-check can come in. It counts the
/// sleeps. Tests only.
class SliceClock final: public IConditionClock
{
  public:
    /// A clock whose sleeps each take @p realSleep of real time.
    /// @param realSleep How long a sleep really blocks, at the most.
    explicit SliceClock(std::chrono::nanoseconds realSleep) noexcept: _realSleep { realSleep } {}

    [[nodiscard]] MonotonicTime now() const noexcept override
    {
        return MonotonicTime { _now.load(std::memory_order_acquire) };
    }

    void waitUntil(std::condition_variable& condition,
                   std::unique_lock<std::mutex>& lock,
                   MonotonicTime deadline) const noexcept override
    {
        _sleeps.fetch_add(1, std::memory_order_acq_rel);
        auto current = _now.load(std::memory_order_acquire);
        while (current < deadline.nanoseconds
               && !_now.compare_exchange_weak(current, deadline.nanoseconds, std::memory_order_acq_rel))
        {
        }
        condition.wait_for(lock, _realSleep);
    }

    /// The sleeps begun: the slices a ConditionWaiter parked for.
    /// @return Their number.
    [[nodiscard]] uint64_t sleeps() const noexcept { return _sleeps.load(std::memory_order_acquire); }

  private:
    std::chrono::nanoseconds _realSleep;
    mutable std::atomic<uint64_t> _now { 0 };
    mutable std::atomic<uint64_t> _sleeps { 0 };
};

/// A SliceClock paired with a ConditionWaiter: the slice fallback in virtual time. Tests only.
class SliceWaitEnvironment final: public IWaitEnvironment
{
  public:
    /// An environment whose waiter parks in slices of @p slice, each blocking @p realSleep at the most.
    /// @param slice The virtual slice.
    /// @param realSleep The real time a slice blocks at the most.
    SliceWaitEnvironment(std::chrono::nanoseconds slice, std::chrono::nanoseconds realSleep) noexcept:
        _clock { realSleep }, _waiter { _clock, slice }
    {
    }

    SliceWaitEnvironment(SliceWaitEnvironment const&) = delete;
    SliceWaitEnvironment(SliceWaitEnvironment&&) = delete;
    SliceWaitEnvironment& operator=(SliceWaitEnvironment const&) = delete;
    SliceWaitEnvironment& operator=(SliceWaitEnvironment&&) = delete;
    ~SliceWaitEnvironment() override = default;

    [[nodiscard]] IAtomicWaiter& waiter() noexcept override { return _waiter; }
    [[nodiscard]] IMonotonicClock const& clock() const noexcept override { return _clock; }
    [[nodiscard]] std::shared_ptr<IInterruptWake> interruptWake() const noexcept override { return {}; }

    /// The clock, for its sleeps.
    /// @return It.
    [[nodiscard]] SliceClock const& sliceClock() const noexcept { return _clock; }

  private:
    SliceClock _clock;
    ConditionWaiter _waiter;
};

/// A ManualClock paired with a waiter on a wake seam (ParkWakeTable): an interrupt wakes the parked thread
/// through the seam, with no slice and no time passing. Tests only.
class SeamWaitEnvironment final: public IWaitEnvironment
{
  public:
    /// An environment parking on @p wake's seam.
    /// @param wake A row this host has (hostParkWakeFactories()).
    /// @return The environment; or why its waiter could not be made.
    [[nodiscard]] static std::expected<std::unique_ptr<SeamWaitEnvironment>, ParkWakeError> create(
        ParkWake wake)
    {
        auto environment = std::unique_ptr<SeamWaitEnvironment> { new SeamWaitEnvironment {} };
        auto waiter = makeParkWakeWaiter(wake, environment->_clock, DefaultParkSpin);
        if (!waiter)
            return std::unexpected { waiter.error() };
        environment->_waiter = std::move(*waiter);
        return environment;
    }

    SeamWaitEnvironment(SeamWaitEnvironment const&) = delete;
    SeamWaitEnvironment(SeamWaitEnvironment&&) = delete;
    SeamWaitEnvironment& operator=(SeamWaitEnvironment const&) = delete;
    SeamWaitEnvironment& operator=(SeamWaitEnvironment&&) = delete;
    ~SeamWaitEnvironment() override = default;

    [[nodiscard]] IAtomicWaiter& waiter() noexcept override { return *_waiter; }
    [[nodiscard]] IMonotonicClock const& clock() const noexcept override { return _clock; }
    [[nodiscard]] std::shared_ptr<IInterruptWake> interruptWake() const noexcept override { return _waiter; }

  private:
    SeamWaitEnvironment() = default;

    ManualClock _clock;
    std::shared_ptr<ParkWakeWaiter> _waiter;
};

} // namespace isoline::runtime::testing
