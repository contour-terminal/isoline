// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <functional>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <ranges>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/ReservedSharedMemoryAllocator.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Waiting.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/runtime/testing/ManualWaitEnvironment.hpp>

using isoline::binary::AddressType;
using isoline::binary::MemoryType;
using isoline::binary::Opcode;
using isoline::binary::Sharing;
using isoline::runtime::atomicPollSite;
using isoline::runtime::atomicStore;
using isoline::runtime::ConditionWaiter;
using isoline::runtime::DefaultParkSpin;
using isoline::runtime::ExpectedValue;
using isoline::runtime::HeapMemoryAllocator;
using isoline::runtime::IAtomicWaiter;
using isoline::runtime::IConditionClock;
using isoline::runtime::IMonotonicClock;
using isoline::runtime::Interrupter;
using isoline::runtime::IWaitEnvironment;
using isoline::runtime::MonotonicForever;
using isoline::runtime::MonotonicTime;
using isoline::runtime::ParkDeadline;
using isoline::runtime::ParkSpin;
using isoline::runtime::ParkWake;
using isoline::runtime::ParkWakeFactory;
using isoline::runtime::ParkWakeTable;
using isoline::runtime::PollSite;
using isoline::runtime::reservedSharedMemoryAllocator;
using isoline::runtime::SharedBoundsStrategy;
using isoline::runtime::SharedLinearMemory;
using isoline::runtime::SharedMemoryOptions;
using isoline::runtime::steadyClock;
using isoline::runtime::Store;
using isoline::runtime::StoreLimits;
using isoline::runtime::StoreServices;
using isoline::runtime::SystemWaitEnvironment;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::waitDeadline;
using isoline::runtime::WaitOutcome;
using isoline::runtime::WaitPolicy;
using isoline::runtime::WaitRecord;
using isoline::runtime::WaitState;
using isoline::runtime::testing::ManualWaitEnvironment;
using isoline::runtime::testing::SeamWaitEnvironment;
using isoline::runtime::testing::SliceWaitEnvironment;

namespace
{

/// How long a test waits for another thread before it fails.
constexpr auto Deadline = std::chrono::seconds { 30 };

/// The address the tests wait on, and the value its bytes hold.
constexpr auto Address = uint64_t { 64 };
constexpr auto Held = uint32_t { 5 };

using WaitResult = std::expected<WaitOutcome, Trap>;

/// Whether @p condition became true within Deadline, re-checked as the thread yields.
bool eventually(std::function<bool()> const& condition)
{
    auto const end = std::chrono::steady_clock::now() + Deadline;
    while (!condition())
    {
        if (std::chrono::steady_clock::now() > end)
            return false;
        std::this_thread::yield();
    }
    return true;
}

/// A store parking through @p environment under @p policy, and a shared memory of one page holding Held at
/// Address.
struct Agent
{
    explicit Agent(IWaitEnvironment& environment, WaitPolicy policy = WaitPolicy::Block):
        store { StoreLimits {},
                StoreServices {
                    .allocator = allocator, .waitEnvironment = &environment, .waitPolicy = policy } },
        memory { *SharedLinearMemory::create(
            MemoryType { .limits = { .min = 1, .max = 1, .addressType = AddressType::I32 },
                         .pageSizeLog2 = isoline::binary::DefaultPageSizeLog2,
                         .sharing = Sharing::Shared },
            std::numeric_limits<uint64_t>::max(),
            SharedBoundsStrategy {},
            SharedMemoryOptions {},
            reservedSharedMemoryAllocator()) }
    {
        atomicStore<uint32_t>(memory->base() + Address, Held);
    }

    /// Waits for Held at Address.
    [[nodiscard]] WaitResult wait(int64_t timeout) const
    {
        return store.atomicWait(*memory, Address, ExpectedValue { .value = Held, .widthBytes = 4 }, timeout);
    }

    /// Waits for Held at Address on a thread of its own.
    [[nodiscard]] std::future<WaitResult> waitAsync(int64_t timeout) const
    {
        return std::async(std::launch::async, [this, timeout] { return wait(timeout); });
    }

    HeapMemoryAllocator allocator;
    Store store;
    std::shared_ptr<SharedLinearMemory> memory;
};

/// Whether @p result is ready within Deadline and is the trap @p code.
bool trapsWith(std::future<WaitResult>& result, TrapCode code)
{
    return result.wait_for(Deadline) == std::future_status::ready
           && result.get() == std::unexpected { Trap { code } };
}

/// Whether @p agent's wait @p result timed out within Deadline. A wait still parked then is notified until it
/// ends, so that its thread ends before the test does.
bool timesOut(Agent const& agent, std::future<WaitResult>& result)
{
    auto const ready = result.wait_for(Deadline) == std::future_status::ready;
    while (result.wait_for(std::chrono::milliseconds { 10 }) != std::future_status::ready)
        static_cast<void>(agent.memory->waiters().notify(Address, 1));
    return ready && result.get() == WaitOutcome::TimedOut;
}

/// A ManualWaitEnvironment whose waiter holds the waiting thread before it parks, until the test lets it go.
class HoldingEnvironment final: public IWaitEnvironment
{
  public:
    [[nodiscard]] IAtomicWaiter& waiter() noexcept override { return _holding; }
    [[nodiscard]] IMonotonicClock const& clock() const noexcept override { return _inner.clock(); }
    [[nodiscard]] std::shared_ptr<isoline::runtime::IInterruptWake> interruptWake() const noexcept override
    {
        return _inner.interruptWake();
    }

    std::atomic<bool> held { false };     ///< The waiting thread reached park().
    std::atomic<bool> released { false }; ///< The test let it go on.

  private:
    class Holding final: public IAtomicWaiter
    {
      public:
        explicit Holding(HoldingEnvironment& owner) noexcept: _owner { &owner } {}

        void park(WaitRecord& record,
                  ParkDeadline const& deadline,
                  Interrupter const& interrupter) noexcept override
        {
            _owner->held.store(true, std::memory_order_release);
            while (!_owner->released.load(std::memory_order_acquire))
                std::this_thread::yield();
            _owner->_inner.waiter().park(record, deadline, interrupter);
        }

        void unpark(WaitRecord& record) noexcept override { _owner->_inner.waiter().unpark(record); }

      private:
        HoldingEnvironment* _owner;
    };

    ManualWaitEnvironment _inner;
    Holding _holding { *this };
};

/// An environment parking through @p waiter on the steady clock, with no interrupt wake.
class WaiterEnvironment final: public IWaitEnvironment
{
  public:
    explicit WaiterEnvironment(IAtomicWaiter& waiter) noexcept: _waiter { &waiter } {}

    [[nodiscard]] IAtomicWaiter& waiter() noexcept override { return *_waiter; }
    [[nodiscard]] IMonotonicClock const& clock() const noexcept override { return steadyClock(); }
    [[nodiscard]] std::shared_ptr<isoline::runtime::IInterruptWake> interruptWake() const noexcept override
    {
        return nullptr;
    }

  private:
    IAtomicWaiter* _waiter;
};

/// The steady clock, whose first waitUntil() lets a wake land in the window between ConditionWaiter::park()'s
/// check and its sleep: another thread marks the record notified and unparks it, as a notify does, while the
/// parked thread still holds the lock. Every sleep has no deadline, so only a wake ends it.
class WakeBeforeSleepClock final: public IConditionClock
{
  public:
    explicit WakeBeforeSleepClock(WaitRecord& record) noexcept: _record { &record } {}

    WakeBeforeSleepClock(WakeBeforeSleepClock const&) = delete;
    WakeBeforeSleepClock(WakeBeforeSleepClock&&) = delete;
    WakeBeforeSleepClock& operator=(WakeBeforeSleepClock const&) = delete;
    WakeBeforeSleepClock& operator=(WakeBeforeSleepClock&&) = delete;
    ~WakeBeforeSleepClock() override { joinWaker(); }

    /// Waits for the waker to return from its unpark(): before the waiter it notifies is destroyed.
    void joinWaker() const noexcept
    {
        if (_waker.joinable())
            _waker.join();
    }

    [[nodiscard]] MonotonicTime now() const noexcept override { return steadyClock().now(); }

    void waitUntil(std::condition_variable& condition,
                   std::unique_lock<std::mutex>& lock,
                   MonotonicTime /*deadline*/) const noexcept override
    {
        if (!_waker.joinable())
        {
            _waker = std::thread { [this] {
                _record->state.store(WaitState::Notified, std::memory_order_release);
                _record->waiter->unpark(*_record);
                _unparked.store(true, std::memory_order_release);
            } };
            // An unpark that took the lock waits for the sleep below to drop it; one that did not has
            // notified already, and the sleep below would miss it. Give the latter the time to show.
            auto const end = std::chrono::steady_clock::now() + std::chrono::milliseconds { 200 };
            while (!_unparked.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < end)
                std::this_thread::yield();
        }
        condition.wait(lock);
    }

  private:
    WaitRecord* _record;
    mutable std::thread _waker;                    ///< The thread that wakes the record; started once.
    mutable std::atomic<bool> _unparked { false }; ///< The waker's unpark() returned.
};

/// The relax() of park()'s spin at which a ParkEnd of the spin happens: past the first clock stride, so that
/// a finite spin has read its clock once before it.
constexpr auto SpinEventRelax = isoline::runtime::ParkSpinClockStride + 8;

/// How a ScriptedParkWake's parked record ends.
enum class ParkEnd : uint8_t
{
    AlreadyNotified,    ///< Notified before park() is called.
    NotifiedInSpin,     ///< Notified at relax() number SpinEventRelax of park()'s spin.
    InterruptedInSpin,  ///< Its store interrupted at relax() number SpinEventRelax of park()'s spin.
    TimesOutInSpin,     ///< Relax() number SpinEventRelax of park()'s spin moves the clock to the deadline.
    NotifiedInBlock,    ///< Notified, and the seam signalled, in the first block().
    InterruptedInBlock, ///< Its store interrupted in the first block().
    TimesOutInBlock,    ///< The first block() moves the clock to the deadline.
};

/// A clock a test moves, counting how often it is read.
class SteppedClock final: public IMonotonicClock
{
  public:
    [[nodiscard]] MonotonicTime now() const noexcept override
    {
        ++_reads;
        return _now;
    }

    /// Moves the clock to @p time.
    void moveTo(MonotonicTime time) noexcept { _now = time; }

    /// How often now() was read.
    [[nodiscard]] uint32_t reads() const noexcept { return _reads; }

  private:
    MonotonicTime _now {};
    mutable uint32_t _reads = 0;
};

/// A park-wake seam that blocks for nothing: the record ends as ParkEnd says, on the parking thread itself,
/// so that each window of ParkWakeWaiter::park() is reached deterministically. It counts the spin's relaxes
/// and the blocks.
class ScriptedParkWake final: public isoline::runtime::ParkWakeWaiter
{
  public:
    ScriptedParkWake(SteppedClock& clock,
                     ParkSpin spin,
                     ParkEnd end,
                     WaitRecord& record,
                     Interrupter& interrupter,
                     MonotonicTime until) noexcept:
        ParkWakeWaiter { clock, spin },
        _clock { &clock },
        _end { end },
        _record { &record },
        _interrupter { &interrupter },
        _until { until }
    {
    }

    uint32_t relaxes = 0; ///< relax() calls.
    uint32_t blocks = 0;  ///< block() calls.

  protected:
    [[nodiscard]] uint32_t arm() noexcept override { return _word; }

    void block(uint32_t ticket, std::optional<std::chrono::nanoseconds> /*timeout*/) noexcept override
    {
        ++blocks;
        // A block nothing ends would sleep for ever: the test fails instead of hanging.
        REQUIRE(blocks == 1);
        REQUIRE(ticket == _word);
        switch (_end)
        {
            case ParkEnd::NotifiedInBlock:
                _record->state.store(WaitState::Notified, std::memory_order_release);
                signal();
                return;
            case ParkEnd::InterruptedInBlock: _interrupter->interrupt(); return;
            case ParkEnd::TimesOutInBlock: _clock->moveTo(_until); return;
            case ParkEnd::AlreadyNotified:
            case ParkEnd::NotifiedInSpin:
            case ParkEnd::InterruptedInSpin:
            case ParkEnd::TimesOutInSpin: return;
        }
    }

    void signal() noexcept override { ++_word; }

    void relax() noexcept override
    {
        ++relaxes;
        if (relaxes != SpinEventRelax)
            return;
        switch (_end)
        {
            case ParkEnd::NotifiedInSpin:
                _record->state.store(WaitState::Notified, std::memory_order_release);
                return;
            case ParkEnd::InterruptedInSpin: _interrupter->interrupt(); return;
            case ParkEnd::TimesOutInSpin: _clock->moveTo(_until); return;
            case ParkEnd::AlreadyNotified:
            case ParkEnd::NotifiedInBlock:
            case ParkEnd::InterruptedInBlock:
            case ParkEnd::TimesOutInBlock: return;
        }
    }

  private:
    SteppedClock* _clock;
    ParkEnd _end;
    WaitRecord* _record;
    Interrupter* _interrupter;
    MonotonicTime _until;
    uint32_t _word = 0;
};

} // namespace

TEST_CASE("Wait.conditionWaiterWakeBetweenCheckAndSleepIsNotLost", "[threading]")
{
    // The wake lands after park()'s check and before its sleep. unpark() takes the lock the check holds, so
    // its notify comes after the sleep began; without the lock it would come before, and be lost.
    auto record = WaitRecord {};
    auto const clock = WakeBeforeSleepClock { record };
    auto waiter = ConditionWaiter { clock, std::chrono::hours { 1 } };
    record.waiter = &waiter;
    auto const interrupter = Interrupter {};
    auto parked = std::async(std::launch::async, [&] { waiter.park(record, ParkDeadline {}, interrupter); });
    CHECK(parked.wait_for(Deadline) == std::future_status::ready);
    // A lost wake is woken again, so the parked thread ends before the test does.
    while (parked.wait_for(std::chrono::milliseconds { 10 }) != std::future_status::ready)
        waiter.unpark(record);
    clock.joinWaker();
    CHECK(record.state.load(std::memory_order_acquire) == WaitState::Notified);
}

TEST_CASE("Wait.interruptWakesParkedWaitThroughTheSeam", "[threading]")
{
    // Every seam this host has ends a wait parked with no deadline at once: virtual time never moves, so no
    // slice can have ended it.
    auto const factories = isoline::runtime::hostParkWakeFactories();
    CHECK(factories.size() <= ParkWakeTable.size());
    for (auto const& factory: factories)
    {
        DYNAMIC_SECTION(ParkWakeTable[static_cast<std::size_t>(factory.wake)].name)
        {
            auto environment = SeamWaitEnvironment::create(factory.wake);
            REQUIRE(environment.has_value());
            auto const agent = Agent { **environment };
            auto result = agent.waitAsync(-1);
            REQUIRE(eventually([&] { return agent.memory->waiters().waiters() == 1; }));
            // Give the waiter time to block in the seam, so the wake must reach it there.
            std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
            agent.store.interrupter()->interrupt();
            CHECK(trapsWith(result, TrapCode::Interrupted));
            CHECK((*environment)->clock().now() == MonotonicTime {});
            CHECK(agent.memory->waiters().waiters() == 0);
        }
    }
}

TEST_CASE("Wait.seamWakesOnNotifyAndTimesOut", "[threading]")
{
    // The seams on the steady clock, blocking at once and spinning first: a notify wakes the parked wait
    // through the seam, and a deadline ends it.
    for (auto const& factory: isoline::runtime::hostParkWakeFactories())
        for (auto const spin: { DefaultParkSpin, ParkSpin { .relaxes = 256 } })
        {
            DYNAMIC_SECTION(ParkWakeTable[static_cast<std::size_t>(factory.wake)].name << ", spin "
                                                                                       << spin.relaxes)
            {
                auto environment = isoline::runtime::SystemWaitEnvironment::create(factory.wake, spin);
                REQUIRE(environment.has_value());
                REQUIRE((*environment)->interruptWake() != nullptr);
                auto const agent = Agent { **environment };
                auto result = agent.waitAsync(-1);
                REQUIRE(eventually([&] { return agent.memory->waiters().waiters() == 1; }));
                std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
                CHECK(agent.memory->waiters().notify(Address, 1) == 1);
                REQUIRE(result.wait_for(Deadline) == std::future_status::ready);
                CHECK(result.get() == WaitOutcome::Woken);
                auto timed = agent.waitAsync(2'000'000);
                CHECK(timesOut(agent, timed));
            }
        }
}

TEST_CASE("Wait.systemEnvironmentParksInSlices", "[threading]")
{
    // The default environment parks in slices on the steady clock and has no wake: a deadline ends a wait,
    // and so does an interrupt, at the end of the slice it falls in.
    auto& environment = isoline::runtime::systemWaitEnvironment();
    CHECK(environment.interruptWake() == nullptr);
    auto const before = environment.clock().now();
    auto const agent = Agent { environment };
    auto timed = agent.waitAsync(3'000'000);
    CHECK(timesOut(agent, timed));
    CHECK(environment.clock().now().nanoseconds - before.nanoseconds >= 3'000'000);
    auto result = agent.waitAsync(-1);
    REQUIRE(eventually([&] { return agent.memory->waiters().waiters() == 1; }));
    agent.store.interrupter()->interrupt();
    CHECK(trapsWith(result, TrapCode::Interrupted));
    CHECK(agent.store.waitPolicy() == WaitPolicy::Block);
}

TEST_CASE("Wait.conditionWaiterTimesOutOnTheDeadline", "[threading]")
{
    // A slice longer than any test: only the deadline, on the steady clock, can end the wait in time.
    auto waiter = ConditionWaiter { steadyClock(), std::chrono::hours { 1 } };
    auto environment = WaiterEnvironment { waiter };
    auto const agent = Agent { environment };
    auto const before = steadyClock().now();
    auto timed = agent.waitAsync(5'000'000);
    CHECK(timesOut(agent, timed));
    CHECK(steadyClock().now().nanoseconds - before.nanoseconds >= 5'000'000);
    CHECK(agent.memory->waiters().waiters() == 0);
}

TEST_CASE("Wait.interruptEndsParkedWaitWithinOneSlice", "[threading]")
{
    // No seam: the condition waiter sees the interrupt when its slice ends. Counted on virtual time, at most
    // one slice passes between the interrupt and the wait's return.
    static constexpr auto Slice = std::chrono::milliseconds { 1 };
    auto environment = SliceWaitEnvironment { Slice, std::chrono::milliseconds { 2 } };
    auto const agent = Agent { environment };
    auto result = agent.waitAsync(-1);
    REQUIRE(eventually([&] { return environment.sliceClock().sleeps() >= 3; }));
    auto const interruptedAt = environment.clock().now();
    agent.store.interrupter()->interrupt();
    CHECK(trapsWith(result, TrapCode::Interrupted));
    auto const elapsed = environment.clock().now().nanoseconds - interruptedAt.nanoseconds;
    CHECK(elapsed <= static_cast<uint64_t>(std::chrono::nanoseconds { Slice }.count()));
}

TEST_CASE("Wait.interruptBeforeWaitNeverParks", "[threading]")
{
    auto environment = ManualWaitEnvironment {};
    auto const agent = Agent { environment };
    agent.store.interrupter()->interrupt();
    CHECK(agent.wait(-1) == std::unexpected { Trap { TrapCode::Interrupted } });
    CHECK(environment.manualWaiter().parks() == 0);
    CHECK(agent.memory->waiters().waiters() == 0);
}

TEST_CASE("Wait.interruptBeatsNotify", "[threading]")
{
    // D7 step 6: a record both notified and interrupted before its wait decides traps Interrupted, and the
    // notify still counted it.
    auto environment = HoldingEnvironment {};
    auto const agent = Agent { environment };
    auto result = agent.waitAsync(-1);
    REQUIRE(eventually([&] { return environment.held.load(std::memory_order_acquire); }));
    CHECK(agent.memory->waiters().notify(Address, 1) == 1);
    agent.store.interrupter()->interrupt();
    environment.released.store(true, std::memory_order_release);
    CHECK(trapsWith(result, TrapCode::Interrupted));
    CHECK(agent.memory->waiters().waiters() == 0);
}

TEST_CASE("Wait.trapPolicyTraps", "[threading]")
{
    // The policy comes before the comparison: a store that must never park traps even where the value
    // differs.
    auto environment = ManualWaitEnvironment {};
    auto const agent = Agent { environment, WaitPolicy::Trap };
    CHECK(agent.store.waitPolicy() == WaitPolicy::Trap);
    CHECK(agent.wait(-1) == std::unexpected { Trap { TrapCode::WaitNotAllowed } });
    CHECK(agent.store.atomicWait(
              *agent.memory, Address, ExpectedValue { .value = Held + 1, .widthBytes = 4 }, 0)
          == std::unexpected { Trap { TrapCode::WaitNotAllowed } });
    CHECK(environment.manualWaiter().parks() == 0);
    CHECK(isoline::runtime::WaitPolicyTable[static_cast<std::size_t>(WaitPolicy::Trap)].rule.contains(
        "WaitNotAllowed"));
}

TEST_CASE("Wait.deadlineSaturates", "[threading]")
{
    STATIC_CHECK(waitDeadline(MonotonicTime { 10 }, -1) == MonotonicForever);
    // At run time too: parkDeadline() never asks it of a negative timeout, which has no deadline to measure.
    for (auto const never: { int64_t { -1 }, std::numeric_limits<int64_t>::min() })
        CHECK(waitDeadline(MonotonicTime { 10 }, never) == MonotonicForever);
    STATIC_CHECK(waitDeadline(MonotonicTime { 10 }, 0) == MonotonicTime { 10 });
    STATIC_CHECK(waitDeadline(MonotonicTime { 10 }, 5) == MonotonicTime { 15 });
    STATIC_CHECK(waitDeadline(MonotonicTime { MonotonicForever.nanoseconds - 10 }, 9)
                 == MonotonicTime { MonotonicForever.nanoseconds - 1 });
    STATIC_CHECK(waitDeadline(MonotonicTime { MonotonicForever.nanoseconds - 10 }, 10) == MonotonicForever);
    STATIC_CHECK(
        waitDeadline(MonotonicTime { MonotonicForever.nanoseconds - 10 }, std::numeric_limits<int64_t>::max())
        == MonotonicForever);

    // Near the clock's end, an INT64_MAX timeout saturates instead of wrapping into the past: the wait parks
    // until the notify, however far the clock moves.
    auto environment = ManualWaitEnvironment { MonotonicTime { std::numeric_limits<uint64_t>::max() - 100 } };
    auto const agent = Agent { environment };
    auto result = agent.waitAsync(std::numeric_limits<int64_t>::max());
    REQUIRE(eventually([&] { return agent.memory->waiters().waiters() == 1; }));
    environment.advance(99);
    CHECK(result.wait_for(std::chrono::milliseconds { 20 }) == std::future_status::timeout);
    CHECK(agent.memory->waiters().notify(Address, 1) == 1);
    REQUIRE(result.wait_for(Deadline) == std::future_status::ready);
    CHECK(result.get() == WaitOutcome::Woken);
}

namespace
{

/// The rounds Wait.interruptLatencyP99 measures per park: enough that the 99th percentile is not the slowest.
constexpr auto LatencyRounds = std::size_t { 1'000 };

/// How long a round's wait has parked before the interrupt, so that the wake must reach it in its park.
constexpr auto ParkedBeforeInterrupt = std::chrono::milliseconds { 2 };

/// The bound spec §7 sets: p99 interrupt-to-return within 10 ms.
constexpr auto InterruptLatencyBound = std::chrono::milliseconds { 10 };

/// The interrupt-to-return times of LatencyRounds waits parked through @p environment with no deadline,
/// each on a thread of its own, from the interrupt to the wait's return on that thread, sorted.
std::vector<std::chrono::steady_clock::duration> interruptLatencies(IWaitEnvironment& environment)
{
    auto latencies = std::vector<std::chrono::steady_clock::duration> {};
    latencies.reserve(LatencyRounds);
    for ([[maybe_unused]] auto const round: std::views::iota(std::size_t { 0 }, LatencyRounds))
    {
        auto const agent = Agent { environment };
        auto returned = std::async(std::launch::async, [&agent] {
            auto const result = agent.wait(-1);
            return std::pair { result, std::chrono::steady_clock::now() };
        });
        REQUIRE(eventually([&] { return agent.memory->waiters().waiters() == 1; }));
        std::this_thread::sleep_for(ParkedBeforeInterrupt);
        auto const interruptedAt = std::chrono::steady_clock::now();
        agent.store.interrupter()->interrupt();
        REQUIRE(returned.wait_for(Deadline) == std::future_status::ready);
        auto const [result, returnedAt] = returned.get();
        REQUIRE(result == std::unexpected { Trap { TrapCode::Interrupted } });
        latencies.push_back(returnedAt - interruptedAt);
    }
    std::ranges::sort(latencies);
    return latencies;
}

/// Prints @p latencies' p50, p99 and slowest under @p name, and checks the p99 against the bound.
void checkInterruptLatencies(std::string_view name,
                             std::vector<std::chrono::steady_clock::duration> const& latencies)
{
    auto const at = [&](std::size_t percent) {
        return latencies[(((percent * latencies.size()) + 99) / 100) - 1];
    };
    auto const microseconds = [](std::chrono::steady_clock::duration duration) {
        return std::chrono::duration<double, std::micro> { duration }.count();
    };
    std::print("Wait.interruptLatencyP99 {} over {} rounds: p50 {:.1f} us, p99 {:.1f} us, max {:.1f} us\n",
               name,
               latencies.size(),
               microseconds(at(50)),
               microseconds(at(99)),
               microseconds(latencies.back()));
    CHECK(at(99) <= InterruptLatencyBound);
}

} // namespace

TEST_CASE("Wait.interruptLatencyP99", "[.perf]")
{
    // Spec §7 on real threads and the steady clock: a wait parked with no deadline returns Interrupted within
    // 10 ms of the interrupt at the 99th percentile, through each wake seam this host has, and in slices
    // where there is none. Wall-clock time, so a Release perf run alone measures it
    // (isoline_interrupt_latency).
    for (auto const& factory: isoline::runtime::hostParkWakeFactories())
    {
        auto const name = ParkWakeTable[static_cast<std::size_t>(factory.wake)].name;
        DYNAMIC_SECTION(name)
        {
            auto environment = isoline::runtime::SystemWaitEnvironment::create(factory.wake, DefaultParkSpin);
            REQUIRE(environment.has_value());
            checkInterruptLatencies(name, interruptLatencies(**environment));
        }
    }
    SECTION("slices")
    {
        checkInterruptLatencies("slices", interruptLatencies(isoline::runtime::systemWaitEnvironment()));
    }
}

TEST_CASE("PollSiteTable.waitTakesOnlyAtomicWait")
{
    // D7 step 2: a wait polls at AtomicWait and nowhere else; every other threads instruction at Atomic.
    for (auto const& row: isoline::binary::OpcodeTable)
    {
        if (row.proposal != isoline::Feature::Threads)
            continue;
        auto const isWait =
            row.opcode == Opcode::MemoryAtomicWait32 || row.opcode == Opcode::MemoryAtomicWait64;
        CHECK(atomicPollSite(row.opcode) == (isWait ? PollSite::AtomicWait : PollSite::Atomic));
    }
    CHECK(atomicPollSite(Opcode::MemoryAtomicNotify) == PollSite::Atomic);
    CHECK(atomicPollSite(Opcode::AtomicFence) == PollSite::Atomic);
}

TEST_CASE("Wait.missingRowIsUnavailable")
{
    // A host without a row refuses it, and the environment built on it, before anything is made.
    auto const clock = isoline::runtime::testing::ManualClock {};
    for (auto const& row: ParkWakeTable)
    {
        CHECK(isoline::runtime::makeParkWakeWaiter(row.wake, clock, DefaultParkSpin, {}).error()
              == isoline::runtime::ParkWakeError::Unavailable);
        CHECK(isoline::runtime::SystemWaitEnvironment::create(row.wake, DefaultParkSpin, {}).error()
              == isoline::runtime::ParkWakeError::Unavailable);
    }
}

TEST_CASE("Wait.seamServesStoresParkingInTurn", "[threading]")
{
    // Two stores on one Pipe environment, parking one after the other: each wait is woken and times out.
    auto environment = SystemWaitEnvironment::create(ParkWake::Pipe, DefaultParkSpin);
    if (!environment)
        SKIP("this host has no pipe row");
    auto const first = Agent { **environment };
    auto const second = Agent { **environment };
    for (auto const* agent: { &first, &second })
    {
        auto result = agent->waitAsync(-1);
        REQUIRE(eventually([&] { return agent->memory->waiters().waiters() == 1; }));
        std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
        CHECK(agent->memory->waiters().notify(Address, 1) == 1);
        REQUIRE(result.wait_for(Deadline) == std::future_status::ready);
        CHECK(result.get() == WaitOutcome::Woken);
        auto timed = agent->waitAsync(2'000'000);
        CHECK(timesOut(*agent, timed));
    }
}

// The contract test below ends the process at a failed check, so it is hidden from the unit run:
// tests/CMakeLists.txt runs it in a process of its own and expects the check's text.

TEST_CASE("Contract.Wait.oneParkerPerSeam", "[.contract]")
{
    // Two stores on one Pipe environment, parking at once: the second park would drain the byte a wake wrote
    // for the first, and leave it parked, so it is refused.
    isoline::runtime::testing::endAtContractViolation();
    auto environment = SystemWaitEnvironment::create(ParkWake::Pipe, DefaultParkSpin);
    if (!environment)
        SKIP("this host has no pipe row");
    auto const first = Agent { **environment };
    auto const second = Agent { **environment };
    auto parked = first.waitAsync(-1);
    REQUIRE(eventually([&] { return first.memory->waiters().waiters() == 1; }));
    // Five seconds: the two parks overlap whichever comes first, even when the first agent is descheduled
    // between its count and its park.
    auto const result = second.wait(5'000'000'000);
    static_cast<void>(result);
    CHECK(first.memory->waiters().notify(Address, 1) == 1);
    CHECK(parked.wait_for(Deadline) == std::future_status::ready);
    FAIL("SURVIVED: a second store parked on one seam");
}

TEST_CASE("Wait.storesOwnEnvironmentPrefersTheFutex", "[threading]")
{
    // A store's own futex environment exists where the factories have the futex row, its waiter the
    // interrupt wake; without the row, the pipe's included, there is none, and the store parks in slices.
    auto const factories = isoline::runtime::hostParkWakeFactories();
    auto const futex = std::ranges::find(factories, ParkWake::Futex, &ParkWakeFactory::wake);
    auto const own = SystemWaitEnvironment::futexForOneStore(DefaultParkSpin);
    REQUIRE((own != nullptr) == (futex != factories.end()));
    if (own != nullptr)
        CHECK(own->interruptWake() != nullptr);
    auto withoutFutex = std::vector<ParkWakeFactory> {};
    for (auto const& row: factories)
        if (row.wake != ParkWake::Futex)
            withoutFutex.push_back(row);
    CHECK(SystemWaitEnvironment::futexForOneStore(DefaultParkSpin, withoutFutex) == nullptr);
}

TEST_CASE("Wait.storesOwnEnvironmentRefusedFallsBackToSlices", "[threading]")
{
    // A futex row whose system refuses it (out of memory, say) makes no environment either: the Threads
    // store that asked gets none, and parks in slices on its own sliced environment (api::Store's
    // waitEnvironmentOf()), rather than failing to be made. The refusal is injected as a futex row that
    // refuses every waiter.
    auto const refusing = std::array {
        ParkWakeFactory { .wake = ParkWake::Futex,
                          .create = [](IMonotonicClock const&, ParkSpin) noexcept
                              -> std::expected<std::shared_ptr<isoline::runtime::ParkWakeWaiter>,
                                               isoline::runtime::ParkWakeError> {
                              return std::unexpected { isoline::runtime::ParkWakeError::HostResources };
                          } },
    };
    auto const created = SystemWaitEnvironment::create(ParkWake::Futex, DefaultParkSpin, refusing);
    REQUIRE_FALSE(created.has_value());
    CHECK(created.error() == isoline::runtime::ParkWakeError::HostResources);
    CHECK(SystemWaitEnvironment::futexForOneStore(DefaultParkSpin, refusing) == nullptr);
}

TEST_CASE("Wait.parkSpinsThenBlocksAndReadsTheClockOnlyWhenItMust")
{
    // ParkWakeWaiter::park() spins first, as many relaxes as the spin it was made with, then blocks. It reads
    // its clock only for a finite deadline, and never at its first check (the deadline's own reading stands
    // in for it), nor once the record or the interrupt ended the park. A finite deadline caps the spin: every
    // ParkSpinClockStride-th later step reads the clock, and a reading past the deadline ends the park
    // without a block.
    constexpr auto Finite = ParkDeadline { .until = MonotonicTime { 1'000 }, .readAt = MonotonicTime { 0 } };
    constexpr auto Forever = ParkDeadline {};
    constexpr auto Stride = isoline::runtime::ParkSpinClockStride;
    constexpr auto Spin = ParkSpin { .relaxes = (3 * Stride) + 4 };
    constexpr auto None = ParkSpin { .relaxes = 0 };
    constexpr auto Steps = Spin.relaxes;
    constexpr auto SpinReads =
        (Steps - 1) / Stride; ///< A full finite spin's reads: steps Stride, 2 Stride, ...
    struct Row
    {
        std::string_view name;
        ParkSpin spin;
        ParkEnd end;
        ParkDeadline deadline;
        uint32_t relaxes;    ///< The spin's relaxes.
        uint32_t blocks;     ///< The blocks.
        uint32_t clockReads; ///< The clock's reads.
    };
    constexpr auto Rows = std::to_array<Row>({
        { "notified before: no spin, no block", Spin, ParkEnd::AlreadyNotified, Forever, 0, 0, 0 },
        { "notified in the spin: no block", Spin, ParkEnd::NotifiedInSpin, Forever, SpinEventRelax, 0, 0 },
        { "notified in the spin, finite: a reading a stride",
          Spin,
          ParkEnd::NotifiedInSpin,
          Finite,
          SpinEventRelax,
          0,
          SpinEventRelax / Stride },
        { "interrupted in the spin: no block, no clock",
          Spin,
          ParkEnd::InterruptedInSpin,
          Forever,
          SpinEventRelax,
          0,
          0 },
        { "timed out in the spin: no block, at the next stride",
          Spin,
          ParkEnd::TimesOutInSpin,
          Finite,
          2 * Stride,
          0,
          2 },
        { "notified in the block, forever", Spin, ParkEnd::NotifiedInBlock, Forever, Steps, 1, 0 },
        { "notified in the block, finite", Spin, ParkEnd::NotifiedInBlock, Finite, Steps, 1, SpinReads + 1 },
        { "interrupted in the block", Spin, ParkEnd::InterruptedInBlock, Finite, Steps, 1, SpinReads + 1 },
        { "timed out in the block", Spin, ParkEnd::TimesOutInBlock, Finite, Steps, 1, SpinReads + 2 },
        { "no spin: blocks at once", None, ParkEnd::NotifiedInBlock, Forever, 0, 1, 0 },
        { "no spin, finite: no clock", None, ParkEnd::NotifiedInBlock, Finite, 0, 1, 0 },
        { "no spin, timed out in the block: one reading", None, ParkEnd::TimesOutInBlock, Finite, 0, 1, 1 },
    });
    for (auto const& row: Rows)
    {
        DYNAMIC_SECTION(row.name)
        {
            auto clock = SteppedClock {};
            auto record = WaitRecord {};
            auto interrupter = Interrupter {};
            auto seam =
                ScriptedParkWake { clock, row.spin, row.end, record, interrupter, row.deadline.until };
            CHECK(seam.spin() == row.spin);
            record.waiter = &seam;
            if (row.end == ParkEnd::AlreadyNotified)
                record.state.store(WaitState::Notified, std::memory_order_release);
            seam.park(record, row.deadline, interrupter);
            CHECK(seam.relaxes == row.relaxes);
            CHECK(seam.blocks == row.blocks);
            CHECK(clock.reads() == row.clockReads);
        }
    }
}
