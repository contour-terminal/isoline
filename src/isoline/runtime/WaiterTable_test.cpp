// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <ranges>
#include <thread>
#include <vector>

#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/WaiterTable.hpp>
#include <isoline/runtime/Waiting.hpp>
#include <isoline/runtime/testing/ManualWaitEnvironment.hpp>

using isoline::runtime::atomicStore;
using isoline::runtime::ExpectedValue;
using isoline::runtime::IAtomicWaiter;
using isoline::runtime::Interrupter;
using isoline::runtime::InterruptState;
using isoline::runtime::MonotonicTime;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::WaitContext;
using isoline::runtime::WaiterTable;
using isoline::runtime::WaitOutcome;
using isoline::runtime::WaitRecord;
using isoline::runtime::waitResultCode;
using isoline::runtime::WaitState;
using isoline::runtime::testing::ManualWaitEnvironment;
using isoline::runtime::testing::ManualWaiter;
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

/// A memory of 4 KiB holding Held at Address, and the queues over it.
struct Memory
{
    alignas(8) std::array<std::byte, 4'096> bytes {};
    WaiterTable table { bytes.data() };

    Memory() { atomicStore<uint32_t>(bytes.data() + Address, Held); }
};

/// A store's half of a wait: its environment's waiter and clock, its interrupter, and the waiter limit.
struct Agent
{
    explicit Agent(IAtomicWaiter& waiter,
                   isoline::runtime::IMonotonicClock const& clock,
                   uint32_t maxWaiters):
        context { .waiter = waiter, .clock = clock, .interrupter = interrupter, .maxWaiters = maxWaiters }
    {
    }

    explicit Agent(ManualWaitEnvironment& environment, uint32_t maxWaiters = 65'536):
        interrupter { environment.interruptWake() },
        context { .waiter = environment.waiter(),
                  .clock = environment.clock(),
                  .interrupter = interrupter,
                  .maxWaiters = maxWaiters }
    {
    }

    Interrupter interrupter;
    WaitContext context;
};

/// Waits on @p address of @p memory on a thread of its own, for Held.
std::future<WaitResult> waitAsync(Memory& memory, Agent& agent, int64_t timeout, uint64_t address = Address)
{
    return std::async(std::launch::async, [&memory, &agent, timeout, address] {
        return memory.table.wait(
            address, ExpectedValue { .value = Held, .widthBytes = 4 }, timeout, agent.context);
    });
}

/// Whether @p result is ready within Deadline and is @p outcome.
bool endsWith(std::future<WaitResult>& result, WaitOutcome outcome)
{
    if (result.wait_for(Deadline) != std::future_status::ready)
        return false;
    auto const value = result.get();
    return value.has_value() && *value == outcome;
}

} // namespace

TEST_CASE("WaiterTable.neighbouringWordsSpreadOverStripes")
{
    // Neighbouring 4-byte words fall in different stripes, and a run of StripeCount words reaches at least
    // half of them, so that waits on nearby addresses rarely share a lock.
    auto stripes = std::array<bool, WaiterTable::StripeCount> {};
    for (auto const word: std::views::iota(uint64_t { 0 }, uint64_t { WaiterTable::StripeCount }))
    {
        auto const stripe = WaiterTable::stripeOf(word * 4);
        REQUIRE(stripe < WaiterTable::StripeCount);
        CHECK(stripe != WaiterTable::stripeOf((word + 1) * 4));
        stripes.at(stripe) = true;
    }
    auto const reached = static_cast<std::size_t>(std::ranges::count(stripes, true));
    CHECK(reached >= WaiterTable::StripeCount / 2);
}

TEST_CASE("WaiterTable.notEqualReturnsOneWithoutParking", "[threading]")
{
    auto memory = Memory {};
    auto environment = ManualWaitEnvironment {};
    auto agent = Agent { environment };
    auto const result =
        memory.table.wait(Address, ExpectedValue { .value = 7, .widthBytes = 4 }, -1, agent.context);
    REQUIRE(result.has_value());
    CHECK(*result == WaitOutcome::NotEqual);
    CHECK(waitResultCode(*result) == 1);
    CHECK(environment.manualWaiter().parks() == 0);
    CHECK(memory.table.waiters() == 0);

    // A 4-byte wait compares the low 32 bits only; an 8-byte wait all 64.
    auto const wide = uint64_t { 0xABCD'0000'0000 } | Held;
    CHECK(memory.table.wait(Address, ExpectedValue { .value = wide, .widthBytes = 8 }, 0, agent.context)
          == WaitOutcome::NotEqual);
    CHECK(memory.table.wait(Address, ExpectedValue { .value = wide, .widthBytes = 4 }, 0, agent.context)
          == WaitOutcome::TimedOut);
    CHECK(memory.table.wait(Address, ExpectedValue { .value = Held, .widthBytes = 8 }, 0, agent.context)
          == WaitOutcome::TimedOut);
}

TEST_CASE("WaiterTable.timeoutZeroComparesFirst", "[threading]")
{
    auto memory = Memory {};
    auto environment = ManualWaitEnvironment {};
    auto agent = Agent { environment };
    CHECK(memory.table.wait(Address, ExpectedValue { .value = Held + 1, .widthBytes = 4 }, 0, agent.context)
          == WaitOutcome::NotEqual);
    CHECK(memory.table.wait(Address, ExpectedValue { .value = Held, .widthBytes = 4 }, 0, agent.context)
          == WaitOutcome::TimedOut);
    CHECK(waitResultCode(WaitOutcome::TimedOut) == 2);
    CHECK(memory.table.waiters() == 0);
}

TEST_CASE("WaiterTable.negativeTimeoutWaitsForever", "[threading]")
{
    // The clock never moves: only the notify ends the wait.
    auto memory = Memory {};
    auto environment = ManualWaitEnvironment {};
    auto agent = Agent { environment };
    auto result = waitAsync(memory, agent, -1);
    REQUIRE(eventually([&] { return memory.table.waiters() == 1; }));
    CHECK(memory.table.notify(Address, 1) == 1);
    CHECK(endsWith(result, WaitOutcome::Woken));
    CHECK(waitResultCode(WaitOutcome::Woken) == 0);
    CHECK(environment.clock().now() == MonotonicTime {});
}

TEST_CASE("WaiterTable.notifyWakesFifo", "[threading]")
{
    auto memory = Memory {};
    auto environment = ManualWaitEnvironment {};
    auto agents = std::array<std::optional<Agent>, 3> {};
    auto results = std::vector<std::future<WaitResult>> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 3 }))
    {
        agents[index].emplace(environment);
        results.push_back(waitAsync(memory, *agents[index], -1));
        REQUIRE(eventually([&] { return memory.table.waiters() == index + 1; }));
    }
    CHECK(memory.table.notify(Address, 2) == 2);
    CHECK(endsWith(results[0], WaitOutcome::Woken));
    CHECK(endsWith(results[1], WaitOutcome::Woken));
    CHECK(results[2].wait_for(std::chrono::milliseconds { 20 }) == std::future_status::timeout);
    CHECK(memory.table.waiters() == 1);
    CHECK(memory.table.notify(Address, 2) == 1);
    CHECK(endsWith(results[2], WaitOutcome::Woken));
}

TEST_CASE("WaiterTable.notifyCountZeroWakesNone", "[threading]")
{
    auto memory = Memory {};
    auto environment = ManualWaitEnvironment {};
    auto agent = Agent { environment };
    auto result = waitAsync(memory, agent, -1);
    REQUIRE(eventually([&] { return memory.table.waiters() == 1; }));
    CHECK(memory.table.notify(Address, 0) == 0);
    CHECK(memory.table.waiters() == 1);
    CHECK(environment.manualWaiter().unparks() == 0);
    CHECK(memory.table.notify(Address, 1) == 1);
    CHECK(endsWith(result, WaitOutcome::Woken));
}

TEST_CASE("WaiterTable.notifyOtherAddressWakesNone", "[threading]")
{
    // Another address of the same stripe: in the same list, and still not woken.
    auto memory = Memory {};
    auto const sameStripe =
        std::ranges::find_if(std::views::iota(uint64_t { 1 }, uint64_t { 1'024 }), [](uint64_t word) {
            return word * 4 != Address && WaiterTable::stripeOf(word * 4) == WaiterTable::stripeOf(Address);
        });
    REQUIRE(*sameStripe < 1'024);
    auto const other = *sameStripe * 4;
    auto environment = ManualWaitEnvironment {};
    auto agent = Agent { environment };
    auto result = waitAsync(memory, agent, -1);
    REQUIRE(eventually([&] { return memory.table.waiters() == 1; }));
    CHECK(memory.table.notify(other, 1) == 0);
    CHECK(memory.table.waiters() == 1);
    CHECK(memory.table.notify(Address, 1) == 1);
    CHECK(endsWith(result, WaitOutcome::Woken));
}

TEST_CASE("WaiterTable.timeoutRemovesUnderLock", "[threading]")
{
    auto memory = Memory {};
    auto environment = ManualWaitEnvironment {};
    auto agent = Agent { environment };
    auto result = waitAsync(memory, agent, 100);
    REQUIRE(eventually([&] { return memory.table.waiters() == 1; }));
    environment.advance(99);
    CHECK(result.wait_for(std::chrono::milliseconds { 20 }) == std::future_status::timeout);
    environment.advance(1);
    CHECK(endsWith(result, WaitOutcome::TimedOut));
    CHECK(memory.table.waiters() == 0);
    CHECK(memory.table.notify(Address, 1) == 0);
}

TEST_CASE("WaiterTable.notifyRacingTimeoutWakesExactlyOnce", "[threading]")
{
    // A notify and a timeout race in every round: either the notify woke the record (it counts it, and the
    // wait is Woken) or the wait removed it first (it does not, and the wait timed out). Never both, never
    // neither. Three threads: the waiter, the notifier, and this one, which moves the clock past the
    // deadline.
    static constexpr auto Rounds = 100'000;
    auto memory = Memory {};
    auto environment = ManualWaitEnvironment {};
    auto agent = Agent { environment };
    auto started = std::atomic<int> { -1 };  // The round the waiter may begin.
    auto racing = std::atomic<int> { -1 };   // The round the notifier may race in.
    auto waited = std::atomic<int> { -1 };   // The last round the waiter finished.
    auto notified = std::atomic<int> { -1 }; // The last round the notifier finished.
    auto outcomes = std::vector<std::optional<WaitOutcome>>(Rounds);
    auto counts = std::vector<uint32_t>(Rounds);
    auto const awaitRound = [](std::atomic<int> const& gate, int round) {
        while (gate.load(std::memory_order_acquire) < round)
            std::this_thread::yield();
    };
    auto waiter = std::async(std::launch::async, [&] {
        for (auto const round: std::views::iota(0, Rounds))
        {
            awaitRound(started, round);
            auto const result = memory.table.wait(
                Address, ExpectedValue { .value = Held, .widthBytes = 4 }, 1, agent.context);
            if (result.has_value())
                outcomes[static_cast<std::size_t>(round)] = *result;
            waited.store(round, std::memory_order_release);
        }
    });
    auto notifier = std::async(std::launch::async, [&] {
        for (auto const round: std::views::iota(0, Rounds))
        {
            awaitRound(racing, round);
            counts[static_cast<std::size_t>(round)] = memory.table.notify(Address, 1);
            notified.store(round, std::memory_order_release);
        }
    });
    for (auto const round: std::views::iota(0, Rounds))
    {
        started.store(round, std::memory_order_release);
        while (memory.table.waiters() == 0)
            std::this_thread::yield();
        racing.store(round, std::memory_order_release);
        environment.advance(1);
        awaitRound(waited, round);
        awaitRound(notified, round);
    }
    REQUIRE(waiter.wait_for(Deadline) == std::future_status::ready);
    REQUIRE(notifier.wait_for(Deadline) == std::future_status::ready);
    auto const exactlyOnce = [&](std::size_t round) {
        return (outcomes[round] == WaitOutcome::Woken && counts[round] == 1)
               || (outcomes[round] == WaitOutcome::TimedOut && counts[round] == 0);
    };
    CHECK(std::ranges::all_of(std::views::iota(std::size_t { 0 }, std::size_t { Rounds }), exactlyOnce));
    CHECK(memory.table.waiters() == 0);
}

TEST_CASE("WaiterTable.interruptedWaiterLeavesTheList", "[threading]")
{
    auto memory = Memory {};
    auto environment = ManualWaitEnvironment {};
    auto agent = Agent { environment };
    auto result = waitAsync(memory, agent, -1);
    REQUIRE(eventually([&] { return memory.table.waiters() == 1; }));
    agent.interrupter.interrupt();
    REQUIRE(result.wait_for(Deadline) == std::future_status::ready);
    CHECK(result.get() == std::unexpected { Trap { TrapCode::Interrupted } });
    CHECK(memory.table.waiters() == 0);
    CHECK(memory.table.notify(Address, 1) == 0);
}

namespace
{

/// A waiter that holds the waiting thread between the wait's unlock and its park, until the test lets it
/// go: the window a notify must not be lost in.
class HoldingWaiter final: public IAtomicWaiter
{
  public:
    explicit HoldingWaiter(ManualWaiter& inner) noexcept: _inner { &inner } {}

    void park(WaitRecord& record, MonotonicTime until, Interrupter const& interrupter) noexcept override
    {
        held.store(true, std::memory_order_release);
        while (!released.load(std::memory_order_acquire))
            std::this_thread::yield();
        _inner->park(record, until, interrupter);
    }

    void unpark(WaitRecord& record) noexcept override { _inner->unpark(record); }

    std::atomic<bool> held { false };     ///< The waiting thread reached park().
    std::atomic<bool> released { false }; ///< The test let it go on.

  private:
    ManualWaiter* _inner;
};

/// A waiter that spins on the record, and whose unpark() takes a while and records when it has returned: what
/// shows whether the stripe's lock is held for the whole unpark.
class SlowUnparkWaiter final: public IAtomicWaiter
{
  public:
    void park(WaitRecord& record, MonotonicTime /*until*/, Interrupter const& interrupter) noexcept override
    {
        while (record.state.load(std::memory_order_acquire) == WaitState::Queued
               && interrupter.state() == InterruptState::Running)
            std::this_thread::yield();
    }

    void unpark(WaitRecord& /*record*/) noexcept override
    {
        std::this_thread::sleep_for(std::chrono::milliseconds { 50 });
        returned.store(true, std::memory_order_release);
    }

    std::atomic<bool> returned { false }; ///< unpark() returned.
};

} // namespace

TEST_CASE("WaiterTable.notifyBetweenUnlockAndParkIsNotLost", "[threading]")
{
    auto memory = Memory {};
    auto environment = ManualWaitEnvironment {};
    auto holding = HoldingWaiter { environment.manualWaiter() };
    auto agent = Agent { holding, environment.clock(), 65'536 };
    auto result = waitAsync(memory, agent, -1);
    REQUIRE(eventually([&] { return holding.held.load(std::memory_order_acquire); }));
    CHECK(memory.table.notify(Address, 1) == 1);
    holding.released.store(true, std::memory_order_release);
    CHECK(endsWith(result, WaitOutcome::Woken));
    CHECK(environment.clock().now() == MonotonicTime {});
}

TEST_CASE("WaiterTable.parkNeverReturnsOnASliceAlone", "[threading]")
{
    // The condition waiter parks in slices of virtual time: a hundred of them end, and the wait, which has
    // no deadline, goes on until the notify.
    auto memory = Memory {};
    auto environment =
        SliceWaitEnvironment { std::chrono::milliseconds { 1 }, std::chrono::microseconds { 50 } };
    auto agent = Agent { environment.waiter(), environment.clock(), 65'536 };
    auto result = waitAsync(memory, agent, -1);
    REQUIRE(eventually([&] { return environment.sliceClock().sleeps() >= 100; }));
    CHECK(result.wait_for(std::chrono::seconds { 0 }) == std::future_status::timeout);
    CHECK(memory.table.notify(Address, 1) == 1);
    CHECK(endsWith(result, WaitOutcome::Woken));
}

TEST_CASE("WaiterTable.unparkCompletesBeforeUnlock", "[threading]")
{
    // The record is on the waiter's stack: the wait must not return, and pop it, while a notify is still in
    // its unpark. It cannot, as long as the stripe's lock is held across the unpark.
    auto memory = Memory {};
    auto environment = ManualWaitEnvironment {};
    auto slow = SlowUnparkWaiter {};
    auto agent = Agent { slow, environment.clock(), 65'536 };
    auto result = std::async(std::launch::async, [&] {
        auto const outcome =
            memory.table.wait(Address, ExpectedValue { .value = Held, .widthBytes = 4 }, -1, agent.context);
        return std::pair { outcome, slow.returned.load(std::memory_order_acquire) };
    });
    REQUIRE(eventually([&] { return memory.table.waiters() == 1; }));
    CHECK(memory.table.notify(Address, 1) == 1);
    REQUIRE(result.wait_for(Deadline) == std::future_status::ready);
    auto const [outcome, unparkReturned] = result.get();
    CHECK(outcome == WaitOutcome::Woken);
    CHECK(unparkReturned);
}

TEST_CASE("WaiterTable.notifyUsesEachRecordsOwnWaiter", "[threading]")
{
    // Two stores wait on one address, each through its own environment: the notify wakes each record through
    // the waiter that parked it.
    auto memory = Memory {};
    auto first = ManualWaitEnvironment {};
    auto second = ManualWaitEnvironment {};
    auto firstAgent = Agent { first };
    auto secondAgent = Agent { second };
    auto firstResult = waitAsync(memory, firstAgent, -1);
    REQUIRE(eventually([&] { return memory.table.waiters() == 1; }));
    auto secondResult = waitAsync(memory, secondAgent, -1);
    REQUIRE(eventually([&] { return memory.table.waiters() == 2; }));
    CHECK(memory.table.notify(Address, 2) == 2);
    CHECK(endsWith(firstResult, WaitOutcome::Woken));
    CHECK(endsWith(secondResult, WaitOutcome::Woken));
    CHECK(first.manualWaiter().unparks() == 1);
    CHECK(second.manualWaiter().unparks() == 1);
}

TEST_CASE("WaiterTable.limitTraps", "[threading]")
{
    static constexpr auto Limit = uint32_t { 64 };
    auto memory = Memory {};
    atomicStore<uint32_t>(memory.bytes.data() + Address + 8, Held);
    auto environment = ManualWaitEnvironment {};
    auto agents = std::vector<std::unique_ptr<Agent>> {};
    auto results = std::vector<std::future<WaitResult>> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, Limit))
    {
        agents.push_back(std::make_unique<Agent>(environment, Limit));
        // Every other one waits on another address: the limit counts the memory's waiters, on every address.
        results.push_back(waitAsync(memory, *agents.back(), -1, index % 2 == 0 ? Address : Address + 8));
    }
    REQUIRE(eventually([&] { return memory.table.waiters() == Limit; }));
    auto extra = Agent { environment, Limit };
    auto const refused =
        memory.table.wait(Address + 8, ExpectedValue { .value = Held, .widthBytes = 4 }, -1, extra.context);
    CHECK(refused == std::unexpected { Trap { TrapCode::WaiterLimitExceeded } });
    CHECK(memory.table.waiters() == Limit);
    // A timeout of 0 never queues, so the full memory times it out rather than refusing it, and never parks.
    auto const parks = environment.manualWaiter().parks();
    CHECK(memory.table.wait(Address + 8, ExpectedValue { .value = Held, .widthBytes = 4 }, 0, extra.context)
          == WaitOutcome::TimedOut);
    CHECK(environment.manualWaiter().parks() == parks);
    CHECK(memory.table.waiters() == Limit);
    CHECK(memory.table.notify(Address, Limit) == Limit / 2);
    CHECK(memory.table.notify(Address + 8, Limit) == Limit / 2);
    CHECK(std::ranges::all_of(
        results, [](std::future<WaitResult>& result) { return endsWith(result, WaitOutcome::Woken); }));
    CHECK(memory.table.waiters() == 0);
}

TEST_CASE("WaiterTable.refusedWaitCountsNoWaiter", "[threading]")
{
    // One waiter is queued. An agent whose store allows one is refused, again and again; one whose store
    // allows two is admitted every time, as the queued record leaves it room: a refused wait never counts,
    // not even for a moment, so it never refuses another.
    // The refused and the admitted agent wait on words of different stripes, so their admissions are not
    // serialized by one stripe's lock and a refused agent's transient count could be seen.
    auto memory = Memory {};
    atomicStore<uint32_t>(memory.bytes.data() + Address + 8, Held);
    atomicStore<uint32_t>(memory.bytes.data() + Address + 12, Held);
    REQUIRE(WaiterTable::stripeOf(Address + 12) != WaiterTable::stripeOf(Address + 8));
    auto& environment = isoline::runtime::systemWaitEnvironment();
    auto queued = Agent { environment.waiter(), environment.clock(), 1 };
    auto parked = waitAsync(memory, queued, -1);
    REQUIRE(eventually([&] { return memory.table.waiters() == 1; }));
    auto stop = std::atomic<bool> { false };
    auto refusing = Agent { environment.waiter(), environment.clock(), 1 };
    auto refusals = std::async(std::launch::async, [&] {
        auto count = 0;
        while (!stop.load(std::memory_order_acquire))
        {
            auto const result = memory.table.wait(
                Address + 12, ExpectedValue { .value = Held, .widthBytes = 4 }, -1, refusing.context);
            count += result == std::unexpected { Trap { TrapCode::WaiterLimitExceeded } } ? 1 : 0;
        }
        return count;
    });
    auto admitted = Agent { environment.waiter(), environment.clock(), 2 };
    auto spurious = 0;
    for (auto const round: std::views::iota(0, 5'000))
    {
        static_cast<void>(round);
        auto const result = memory.table.wait(
            Address + 8, ExpectedValue { .value = Held, .widthBytes = 4 }, 1'000, admitted.context);
        spurious += result.has_value() ? 0 : 1;
    }
    stop.store(true, std::memory_order_release);
    REQUIRE(refusals.wait_for(Deadline) == std::future_status::ready);
    CHECK(refusals.get() > 0);
    CHECK(spurious == 0);
    CHECK(memory.table.notify(Address, 1) == 1);
    CHECK(endsWith(parked, WaitOutcome::Woken));
    CHECK(memory.table.waiters() == 0);
}

TEST_CASE("WaiterTable.timeoutLeavesTheOthersQueued", "[threading]")
{
    // The record between two others times out: it leaves the list, and the two around it stay in their order.
    auto memory = Memory {};
    auto forever = ManualWaitEnvironment {};
    auto timed = ManualWaitEnvironment {};
    auto first = Agent { forever };
    auto middle = Agent { timed };
    auto last = Agent { forever };
    auto firstResult = waitAsync(memory, first, -1);
    REQUIRE(eventually([&] { return memory.table.waiters() == 1; }));
    auto middleResult = waitAsync(memory, middle, 100);
    REQUIRE(eventually([&] { return memory.table.waiters() == 2; }));
    auto lastResult = waitAsync(memory, last, -1);
    REQUIRE(eventually([&] { return memory.table.waiters() == 3; }));
    timed.advance(100);
    CHECK(endsWith(middleResult, WaitOutcome::TimedOut));
    CHECK(memory.table.waiters() == 2);
    CHECK(memory.table.notify(Address, 1) == 1);
    CHECK(endsWith(firstResult, WaitOutcome::Woken));
    CHECK(lastResult.wait_for(std::chrono::milliseconds { 20 }) == std::future_status::timeout);
    CHECK(memory.table.notify(Address, 1) == 1);
    CHECK(endsWith(lastResult, WaitOutcome::Woken));
}
