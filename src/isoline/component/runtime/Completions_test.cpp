// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <expected>
#include <latch>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <semaphore>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/Completions.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Waiting.hpp>
#include <isoline/runtime/testing/ReportedContractChecks.hpp>
#include <isoline/testing/JoiningThread.hpp>

using isoline::component::canonical::LiveBytesBudget;
using isoline::component::canonical::Trap;
using isoline::component::canonical::TrapCode;
using isoline::component::canonical::trapOf;
using isoline::component::runtime::CallError;
using isoline::component::runtime::CompletionHandle;
using isoline::component::runtime::CompletionQueue;
using isoline::component::runtime::ComponentStore;
using isoline::component::runtime::ComponentStoreConfig;
using isoline::component::runtime::HostCallBytes;
using isoline::component::runtime::ICompletionWork;
using isoline::component::runtime::IStoreWaker;
using isoline::component::runtime::LoopWakes;
using isoline::runtime::ConditionWaiter;
using isoline::runtime::Interrupter;
using isoline::runtime::parkDeadline;
using isoline::runtime::steadyClock;
using isoline::runtime::WaitRecord;
using isoline::runtime::WaitState;
using isoline::runtime::testing::ReportedContractChecks;
using isoline::testing::JoiningThread;

namespace
{

/// The longest a test waits for a wake before it fails: far past the 10 ms a post is delayed by.
constexpr auto WakeDeadline = std::chrono::seconds { 10 };

/// A completion's work that counts how often it ran.
class CountingWork final: public ICompletionWork
{
  public:
    [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& /*store*/) noexcept override
    {
        ++calls;
        return {};
    }

    uint32_t calls = 0; ///< How often it ran.
};

/// A waiter that counts its unparks, parking through a ConditionWaiter whose slice outlasts WakeDeadline: so
/// that only an unpark ends a park before its deadline, and a post that forgot to unpark is seen.
class CountingWaiter final: public isoline::runtime::IAtomicWaiter
{
  public:
    void park(WaitRecord& record,
              isoline::runtime::ParkDeadline const& deadline,
              Interrupter const& interrupter) noexcept override
    {
        _waiter.park(record, deadline, interrupter);
    }

    void unpark(WaitRecord& record) noexcept override
    {
        unparks.fetch_add(1, std::memory_order_relaxed);
        _waiter.unpark(record);
    }

    std::atomic<uint32_t> unparks { 0 }; ///< How often a post unparked it.

  private:
    ConditionWaiter _waiter { steadyClock(), std::chrono::nanoseconds { WakeDeadline } * 6 };
};

/// How long a stress case runs at most, whatever its round count: so that a slow lane (ASan, TSan, an
/// emulator) ends it early instead of nearing its timeout.
constexpr auto StressBudget = std::chrono::milliseconds { 500 };

/// The time a stress case has: StressBudget from its construction. Its rounds are bounded in count too.
class StressClock
{
  public:
    /// Whether the budget is spent.
    /// @return True once StressBudget has passed since its construction.
    [[nodiscard]] bool isSpent() const { return std::chrono::steady_clock::now() - _began >= StressBudget; }

  private:
    std::chrono::steady_clock::time_point _began = std::chrono::steady_clock::now();
};

/// Waits until @p reached holds, for WakeDeadline at most.
/// @param reached The condition, polled.
/// @return True when it held before the deadline.
template <typename Condition>
[[nodiscard]] bool waitUntil(Condition const& reached)
{
    auto const deadline = std::chrono::steady_clock::now() + WakeDeadline;
    while (!reached())
    {
        if (std::chrono::steady_clock::now() > deadline)
            return false;
        std::this_thread::yield();
    }
    return true;
}

/// A completion's work that notes the order the records ran in.
class OrderedWork final: public ICompletionWork
{
  public:
    /// @param id What it notes.
    /// @param order Where it notes it.
    OrderedWork(uint32_t id, std::shared_ptr<std::vector<uint32_t>> order):
        _id { id }, _order { std::move(order) }
    {
    }

    [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& /*store*/) noexcept override
    {
        _order->push_back(_id);
        return {};
    }

  private:
    uint32_t _id;
    std::shared_ptr<std::vector<uint32_t>> _order;
};

/// An engine and an empty component store of it.
struct StoreFixture
{
    isoline::api::Engine engine { isoline::api::EngineConfig {} };
    isoline::api::HeapMemoryAllocator allocator {};
    std::unique_ptr<ComponentStore> store =
        std::make_unique<ComponentStore>(engine, allocator, ComponentStoreConfig {});
};

/// Opens a record on @p queue for @p work (REQUIREd to be charged).
/// @param queue The queue.
/// @param work Its work.
/// @return The record's handle.
[[nodiscard]] CompletionHandle openRecord(CompletionQueue& queue, std::shared_ptr<ICompletionWork> work)
{
    auto opened = queue.open(std::move(work));
    REQUIRE(opened.has_value());
    return *opened;
}

} // namespace

TEST_CASE("Completions.postFromAnotherThreadWakesWaiter", "[threading]")
{
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto const work = std::make_shared<CountingWork>();
    auto const handle = openRecord(queue, work);

    auto waiter = CountingWaiter {};
    auto const interrupter = Interrupter {};
    auto record = WaitRecord { .waiter = &waiter };
    auto const parkedAt = std::chrono::steady_clock::now();
    {
        auto const attached = queue.attach(record);
        auto poster = JoiningThread { [handle] {
            std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
            handle.post();
        } };
        waiter.park(record,
                    parkDeadline(steadyClock(), std::chrono::nanoseconds { WakeDeadline }.count()),
                    interrupter);
    }
    auto const parked = std::chrono::steady_clock::now() - parkedAt;

    // Woken by the post's unpark, not by the deadline: the waiter's slice is longer than the deadline, so
    // nothing else ends the park early.
    CHECK(record.state.load(std::memory_order_acquire) == WaitState::Notified);
    CHECK(waiter.unparks.load(std::memory_order_relaxed) == 1);
    CHECK(parked < WakeDeadline);
    CHECK(queue.drain(*fixture.store) == 1);
    CHECK(work->calls == 1);
}

TEST_CASE("Completions.postIsIdempotentUntilDrained")
{
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto const work = std::make_shared<CountingWork>();
    auto const handle = openRecord(queue, work);
    CHECK(queue.outstanding() == 1);

    handle.post();
    handle.post();
    CHECK(queue.drain(*fixture.store) == 1);
    CHECK(work->calls == 1);
    CHECK(queue.drain(*fixture.store) == 0);

    // Drained, the record is open again: the next completion of the same call posts it anew.
    handle.post();
    CHECK(queue.drain(*fixture.store) == 1);
    CHECK(work->calls == 2);
    CHECK(queue.outstanding() == 1);

    // Released, its handle is stale: a post through it does nothing.
    handle.release();
    CHECK(queue.outstanding() == 0);
    handle.post();
    CHECK(queue.drain(*fixture.store) == 0);
    CHECK(work->calls == 2);
}

TEST_CASE("Completions.drainRunsInPostOrder")
{
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();

    auto const order = std::make_shared<std::vector<uint32_t>>();
    order->reserve(3);
    auto const first = openRecord(queue, std::make_shared<OrderedWork>(1, order));
    auto const second = openRecord(queue, std::make_shared<OrderedWork>(2, order));
    auto const third = openRecord(queue, std::make_shared<OrderedWork>(3, order));
    third.post();
    first.post();
    second.post();
    CHECK(queue.drain(*fixture.store) == 3);
    CHECK(*order == std::vector<uint32_t> { 3, 1, 2 });
}

TEST_CASE("Completions.workPostingItselfRunsInTheNextDrain")
{
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();

    /// Posts its own record again each time it runs, as a host end completing once more would.
    class RepostingWork final: public ICompletionWork
    {
      public:
        [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& /*store*/) noexcept override
        {
            ++calls;
            handle->post();
            return {};
        }

        std::optional<CompletionHandle> handle {};
        uint32_t calls = 0;
    };

    auto const work = std::make_shared<RepostingWork>();
    work->handle = openRecord(queue, work);
    work->handle->post();
    // Each drain runs only what was posted when it began, so a record posting itself cannot keep it going.
    CHECK(queue.drain(*fixture.store) == 1);
    CHECK(queue.drain(*fixture.store) == 1);
    CHECK(work->calls == 2);
    work->handle->release();
    work->handle.reset();
}

TEST_CASE("Completions.releasingAPostedRecordUnlinksIt")
{
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto const kept = std::make_shared<CountingWork>();
    auto const dropped = std::make_shared<CountingWork>();
    auto const keptHandle = openRecord(queue, kept);
    auto const droppedHandle = openRecord(queue, dropped);
    droppedHandle.post();
    keptHandle.post();
    droppedHandle.release();
    CHECK(queue.drain(*fixture.store) == 1);
    CHECK(kept->calls == 1);
    CHECK(dropped->calls == 0);
}

TEST_CASE("Completions.attachAfterPostIsNotifiedAtOnce")
{
    // A post that lands between a loop's drain and its attach must not be lost: the attach sees it.
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto const handle = openRecord(queue, std::make_shared<CountingWork>());
    handle.post();

    auto waiter = ConditionWaiter { steadyClock(), isoline::runtime::DefaultWaitInterruptSlice };
    auto record = WaitRecord { .waiter = &waiter };
    {
        auto const attached = queue.attach(record);
    }
    CHECK(record.state.load(std::memory_order_acquire) == WaitState::Notified);
    CHECK(queue.drain(*fixture.store) == 1);
}

TEST_CASE("Completions.wakeEndsAParkWithoutARecord")
{
    // An atomic wait suspended on a fiber wakes the loop with no completion of its own
    // (CompletionQueue::wake(), WaitPolicy::Suspend): a loop that parks for one parks with nothing
    // outstanding, a wake before its attach is not lost, and a wake ends its park.
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto waiter = CountingWaiter {};
    auto const stateOnceAttached = [&](LoopWakes wakes) {
        auto record = WaitRecord { .waiter = &waiter };
        auto const attached = queue.attach(record, wakes);
        return record.state.load(std::memory_order_acquire);
    };
    CHECK(stateOnceAttached(LoopWakes::AlsoWake) == WaitState::Queued);
    CHECK(stateOnceAttached(LoopWakes::CompletionsOnly) == WaitState::Notified);

    // A wake that found nobody attached ends the next park at once, and only that one.
    queue.wake();
    CHECK(stateOnceAttached(LoopWakes::AlsoWake) == WaitState::Notified);
    CHECK(stateOnceAttached(LoopWakes::AlsoWake) == WaitState::Queued);

    // A wake from another thread ends a parked loop, through its waiter.
    auto record = WaitRecord { .waiter = &waiter };
    {
        auto const attached = queue.attach(record, LoopWakes::AlsoWake);
        auto waker = std::thread { [&] { queue.wake(); } };
        waiter.park(record, isoline::runtime::ParkDeadline {}, *fixture.store->coreStore().interrupter());
        waker.join();
    }
    CHECK(record.state.load(std::memory_order_acquire) == WaitState::Notified);
    CHECK(waiter.unparks.load() == 1);
}

TEST_CASE("Completions.attachWithNothingOutstandingIsNotifiedAtOnce")
{
    // Nothing would ever post or release, so a park would not end: the last release may have landed between
    // the loop's look at outstanding() and its attach.
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto waiter = CountingWaiter {};
    auto const stateOnceAttached = [&] {
        auto record = WaitRecord { .waiter = &waiter };
        auto const attached = queue.attach(record);
        return record.state.load(std::memory_order_acquire);
    };
    CHECK(stateOnceAttached() == WaitState::Notified);

    auto const handle = openRecord(queue, std::make_shared<CountingWork>());
    CHECK(stateOnceAttached() == WaitState::Queued);
    handle.release();
    CHECK(stateOnceAttached() == WaitState::Notified);
    // Nobody parks yet, so nothing is unparked.
    CHECK(waiter.unparks.load(std::memory_order_relaxed) == 0);
}

TEST_CASE("Completions.releaseWakesTheAttachedWaitOnce")
{
    // The first release after the attach wakes the wait, its records still outstanding or not; a later one
    // finds it woken.
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto const first = openRecord(queue, std::make_shared<CountingWork>());
    auto const second = openRecord(queue, std::make_shared<CountingWork>());
    auto waiter = CountingWaiter {};
    auto record = WaitRecord { .waiter = &waiter };
    auto const attached = queue.attach(record);
    REQUIRE(record.state.load(std::memory_order_acquire) == WaitState::Queued);
    first.release();
    CHECK(record.state.load(std::memory_order_acquire) == WaitState::Notified);
    second.release();
    CHECK(record.state.load(std::memory_order_acquire) == WaitState::Notified);
    CHECK(waiter.unparks.load(std::memory_order_relaxed) == 1);
}

TEST_CASE("Completions.recordsAreChargedToLiveBytes")
{
    auto const budget = std::make_shared<LiveBytesBudget>(HostCallBytes * 2);
    auto const queue = CompletionQueue::create(budget);
    auto const first = openRecord(*queue, std::make_shared<CountingWork>());
    auto const second = openRecord(*queue, std::make_shared<CountingWork>());
    CHECK(budget->live() == HostCallBytes * 2);

    auto const refused = queue->open(std::make_shared<CountingWork>());
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == TrapCode::LiveValueBytes);
    CHECK(queue->outstanding() == 2);

    // A released slot is reused, charged again.
    first.release();
    CHECK(budget->live() == HostCallBytes);
    [[maybe_unused]] auto const third = openRecord(*queue, std::make_shared<CountingWork>());
    CHECK(budget->live() == HostCallBytes * 2);
}

TEST_CASE("Completions.staleHandleMissesTheReusedSlot")
{
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto const first = openRecord(queue, std::make_shared<CountingWork>());
    first.release();
    auto const work = std::make_shared<CountingWork>();
    auto const second = openRecord(queue, work);
    first.post(); // stale: the slot is second's now
    CHECK(queue.drain(*fixture.store) == 0);
    second.post();
    CHECK(queue.drain(*fixture.store) == 1);
    CHECK(work->calls == 1);
}

TEST_CASE("Completions.drainStopsAtTheTailItBeganWith")
{
    // A and B are posted; A's work releases B and posts C. The drain ends with A, as B was its last record:
    // C, posted after the drain began, runs in the next one.
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();

    /// Releases one record and posts another, once.
    class SwappingWork final: public ICompletionWork
    {
      public:
        [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& /*store*/) noexcept override
        {
            ++calls;
            releasing->release();
            posting->post();
            return {};
        }

        std::optional<CompletionHandle> releasing {};
        std::optional<CompletionHandle> posting {};
        uint32_t calls = 0;
    };

    auto const swapping = std::make_shared<SwappingWork>();
    auto const released = std::make_shared<CountingWork>();
    auto const late = std::make_shared<CountingWork>();
    auto const a = openRecord(queue, swapping);
    swapping->releasing = openRecord(queue, released);
    swapping->posting = openRecord(queue, late);
    a.post();
    swapping->releasing->post();

    CHECK(queue.drain(*fixture.store) == 1);
    CHECK(swapping->calls == 1);
    CHECK(released->calls == 0);
    CHECK(late->calls == 0);
    CHECK(queue.drain(*fixture.store) == 1);
    CHECK(late->calls == 1);
}

TEST_CASE("Completions.teardownReleasesTheRecords")
{
    // Reconciliation item 9: the store's end releases every record, posted or not, and their bytes; a post
    // after it does nothing.
    auto fixture = StoreFixture {};
    auto const budget = fixture.store->liveBytes();
    auto const before = budget->live();
    auto const posted = std::make_shared<CountingWork>();
    auto const open = std::make_shared<CountingWork>();
    auto const postedHandle = openRecord(fixture.store->completions(), posted);
    auto const openHandle = openRecord(fixture.store->completions(), open);
    postedHandle.post();
    CHECK(budget->live() == before + (HostCallBytes * 2));

    fixture.store.reset();

    CHECK(budget->live() == before);
    CHECK(posted.use_count() == 1);
    CHECK(open.use_count() == 1);
    CHECK(posted->calls == 0);
    postedHandle.post();
    openHandle.post();
}

TEST_CASE("Completions.closedQueueIgnoresWakes")
{
    auto const queue = CompletionQueue::create(std::make_shared<LiveBytesBudget>(HostCallBytes));
    queue->close();
    queue->wake();
    // Closing it again, as the store's end does, changes nothing either.
    queue->close();
    CHECK(queue->outstanding() == 0);
}

namespace
{

/// A store waker that counts its wakes, from any thread.
class CountingStoreWaker final: public IStoreWaker
{
  public:
    void wake() noexcept override { wakes.fetch_add(1, std::memory_order_relaxed); }

    std::atomic<uint32_t> wakes { 0 }; ///< How often it was woken.
};

} // namespace

TEST_CASE("Completions.storeWakerHearsPostsReleasesAndWakes")
{
    auto const waker = std::make_shared<CountingStoreWaker>();
    auto const queue = CompletionQueue::create(std::make_shared<LiveBytesBudget>(2 * HostCallBytes), waker);
    auto const posted = queue->open(std::make_shared<CountingWork>());
    REQUIRE(posted.has_value());
    CHECK(waker->wakes == 0);
    // A post from another thread is a completion the store's loop must see.
    {
        auto const poster = JoiningThread { [&] { posted->post(); } };
    }
    CHECK(waker->wakes == 1);
    // A post of a record posted already changes nothing the loop awaits.
    posted->post();
    CHECK(waker->wakes == 1);
    // A release changes what is outstanding, which a loop that ticks must look at again.
    posted->release();
    CHECK(waker->wakes == 2);
    // A wake of a fiber-suspended atomic wait.
    queue->wake();
    CHECK(waker->wakes == 3);
    // Once closed, the queue wakes nobody.
    auto const late = queue->open(std::make_shared<CountingWork>());
    REQUIRE(late.has_value());
    queue->close();
    late->post();
    late->release();
    queue->wake();
    CHECK(waker->wakes == 3);
}

TEST_CASE("Completions.queueWithoutStoreWakerWakesNobody")
{
    auto const queue = CompletionQueue::create(std::make_shared<LiveBytesBudget>(HostCallBytes), nullptr);
    auto const posted = queue->open(std::make_shared<CountingWork>());
    REQUIRE(posted.has_value());
    posted->post();
    posted->release();
    queue->wake();
    CHECK(queue->outstanding() == 0);
}

TEST_CASE("Completions.closeChecksTheQueueNotTheStack")
{
    // GCC 16.2 evaluates a contract assertion in a lambda against the closure rather than the `this` it
    // captured: close()'s check that nothing is attached once read a stack word beside its closure, and
    // aborted every `isoline run` of a component. Non-zero bytes where that word lies make the misread fail
    // on an enforcing build every time; the queue's own state, nothing attached, must be what is checked.
    auto const queue = CompletionQueue::create(std::make_shared<LiveBytesBudget>(HostCallBytes));
    auto waiter = CountingWaiter {};
    auto record = WaitRecord { .waiter = &waiter };
    std::ignore = queue->attach(record);
    auto junk = std::array<uint8_t volatile, 512> {};
    for (auto& byte: junk)
        byte = 0xA5;
    queue->close();
    CHECK(junk[0] == 0xA5);
    CHECK(queue->outstanding() == 0);
}

TEST_CASE("Completions.storeEndClosesTheQueueItShares")
{
    // A post holding the queue alive across the store's end must not leave the close to the poster's thread:
    // the store closes it in its destructor, on its own thread, even while another reference keeps it.
    auto fixture = StoreFixture {};
    auto const budget = fixture.store->liveBytes();
    auto const before = budget->live();
    auto const work = std::make_shared<CountingWork>();
    auto const handle = openRecord(fixture.store->completions(), work);
    handle.post();
    auto const kept = fixture.store->completions().shared_from_this();

    fixture.store.reset();

    CHECK(kept->outstanding() == 0);
    CHECK(budget->live() == before);
    CHECK(work.use_count() == 1);
    handle.post();
    CHECK(kept->outstanding() == 0);
}

TEST_CASE("Completions.resolveRacingStoreDestruction", "[threading]")
{
    // Review Focus 3: a completion resolving on another thread while the store goes. The post either lands
    // before the store's end, which releases it unrun, or finds the queue gone or closed and does nothing.
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    auto allocator = isoline::api::HeapMemoryAllocator {};
    for ([[maybe_unused]] auto const iteration: std::views::iota(0, 1000))
    {
        auto store = std::make_unique<ComponentStore>(engine, allocator, ComponentStoreConfig {});
        auto const work = std::make_shared<CountingWork>();
        auto const handle = openRecord(store->completions(), work);
        auto start = std::latch { 2 };
        {
            auto poster = JoiningThread { [&start, handle] {
                start.arrive_and_wait();
                handle.post();
                handle.post();
            } };
            start.arrive_and_wait();
            store.reset();
        }
        CHECK(work.use_count() == 1);
        CHECK(work->calls == 0);
    }
}

TEST_CASE("Completions.releaseRacingStoreDestruction", "[threading]")
{
    // A host gives up its completions while the store goes: each record's bytes go back once, by its release
    // or by the store's end, which counts only the records still open. A work ends where its record was
    // released, on the host's thread or in close(), which tells how often the two met: rounds in which both
    // released some.
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto const clock = StressClock {};

    /// Counts where the works of a round end.
    struct Ends
    {
        std::thread::id storeThread = std::this_thread::get_id(); ///< Where close() runs.
        std::atomic<uint32_t> byRelease { 0 };                    ///< The works that ended elsewhere.
        std::atomic<uint32_t> byClose { 0 };                      ///< Those that ended there.
    };

    /// Notes the thread it ends on.
    class EndingWork final: public ICompletionWork
    {
      public:
        explicit EndingWork(Ends& ends) noexcept: _ends { &ends } {}
        EndingWork(EndingWork const&) = delete;
        EndingWork& operator=(EndingWork const&) = delete;
        EndingWork(EndingWork&&) = delete;
        EndingWork& operator=(EndingWork&&) = delete;
        ~EndingWork() override
        {
            ++(std::this_thread::get_id() == _ends->storeThread ? _ends->byClose : _ends->byRelease);
        }

        [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& /*store*/) noexcept override
        {
            return {};
        }

      private:
        Ends* _ends;
    };

    constexpr auto Records = 128U;
    auto miscounted = 0U;
    auto kept = 0U;
    auto met = 0U;
    for (auto const round: std::views::iota(0U, 1000U))
    {
        if (round > 2 && clock.isSpent())
            break;
        auto ends = Ends {};
        auto store = std::make_unique<ComponentStore>(engine, allocator, ComponentStoreConfig {});
        auto const budget = store->liveBytes();
        auto const before = budget->live();
        auto handles = std::vector<CompletionHandle> {};
        for ([[maybe_unused]] auto const record: std::views::iota(0U, Records))
            handles.push_back(openRecord(store->completions(), std::make_shared<EndingWork>(ends)));
        handles.back().post();
        auto began = std::latch { 1 };
        {
            auto host = JoiningThread { [&began, &handles] {
                for (auto const& handle: handles)
                {
                    handle.release();
                    if (&handle == &handles.front())
                        began.count_down();
                }
            } };
            // The host has released one by now, and goes on while the store ends.
            began.wait();
            store.reset();
        }
        // Closing turned every later release into nothing, so nothing is below the bytes it began with.
        if (budget->live() != before)
            ++miscounted;
        if (ends.byRelease + ends.byClose != Records)
            ++kept;
        if (ends.byRelease != 0 && ends.byClose != 0)
            ++met;
    }
    CHECK(miscounted == 0);
    CHECK(kept == 0);
    CHECK(met > 0);
}

TEST_CASE("Completions.workEndingAfterCloseMayReleaseASibling")
{
    // close() drops the works after the queue is closed: a work whose end releases another record it holds
    // finds the queue closed, and its release does nothing, as a post would.
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();

    /// Releases its sibling's record when it ends.
    class ReleasingWork final: public ICompletionWork
    {
      public:
        ReleasingWork() = default;
        ReleasingWork(ReleasingWork const&) = delete;
        ReleasingWork& operator=(ReleasingWork const&) = delete;
        ReleasingWork(ReleasingWork&&) = delete;
        ReleasingWork& operator=(ReleasingWork&&) = delete;
        ~ReleasingWork() override
        {
            if (sibling)
                sibling->release();
        }
        [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& /*store*/) noexcept override
        {
            return {};
        }

        std::optional<CompletionHandle> sibling {}; ///< The record it releases at its end.
    };

    auto const budget = fixture.store->liveBytes();
    auto const before = budget->live();
    auto work = std::make_shared<ReleasingWork>();
    std::ignore = openRecord(queue, work);
    work->sibling = openRecord(queue, std::make_shared<CountingWork>());
    work.reset();

    fixture.store.reset();
    CHECK(budget->live() == before);
}

TEST_CASE("Completions.drainUnderAWorkRunsTheRest")
{
    // A work may call into the store, whose loops drain in turn: the inner drain runs what is posted by then,
    // in post order, what a work posted meanwhile included, and leaves the outer one nothing of its own. A
    // record released under it is not run by either.
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto const order = std::make_shared<std::vector<uint32_t>>();

    /// Notes itself, posts and releases what it is told to, and drains.
    class DrainingWork final: public ICompletionWork
    {
      public:
        explicit DrainingWork(std::shared_ptr<std::vector<uint32_t>> order) noexcept:
            _order { std::move(order) }
        {
        }

        [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& store) noexcept override
        {
            _order->push_back(1);
            posting->post();
            releasing->release();
            inner = store.completions().drain(store);
            return {};
        }

        std::optional<CompletionHandle> posting {};
        std::optional<CompletionHandle> releasing {};
        std::expected<std::size_t, CallError> inner { 0 }; ///< What its drain returned.

      private:
        std::shared_ptr<std::vector<uint32_t>> _order;
    };

    auto const draining = std::make_shared<DrainingWork>(order);
    auto const first = openRecord(queue, draining);
    auto const second = openRecord(queue, std::make_shared<OrderedWork>(2, order));
    auto const last = openRecord(queue, std::make_shared<OrderedWork>(3, order));
    draining->posting = openRecord(queue, std::make_shared<OrderedWork>(4, order));
    draining->releasing = last;
    first.post();
    second.post();
    last.post();

    CHECK(queue.drain(*fixture.store) == 1);
    CHECK(draining->inner == 2);
    CHECK(*order == std::vector<uint32_t> { 1, 2, 4 });
    CHECK(queue.drain(*fixture.store) == 0);
}

TEST_CASE("Completions.drainEndsAtAFailureOrALockdown")
{
    // The first work that fails is the drain's failure, and one that leaves the store locked down, its
    // failure swallowed, ends it as well: the rest stays posted and unrun, until the store's end releases it.
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();

    /// How a work ends the drain.
    enum class Ending : uint8_t
    {
        Fails,    ///< It returns a trap.
        Swallows, ///< It leaves the store locked down, and says nothing.
    };

    class EndingWork final: public ICompletionWork
    {
      public:
        explicit EndingWork(Ending ending) noexcept: _ending { ending } {}

        [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& store) noexcept override
        {
            if (_ending == Ending::Fails)
                return std::unexpected { CallError { trapOf(TrapCode::CannotLeave) } };
            store.lockDown();
            return {};
        }

      private:
        Ending _ending;
    };

    auto const how = GENERATE(Ending::Fails, Ending::Swallows);
    auto const rest = std::make_shared<CountingWork>();
    auto const ending = openRecord(queue, std::make_shared<EndingWork>(how));
    auto const after = openRecord(queue, rest);
    ending.post();
    after.post();

    auto const drained = queue.drain(*fixture.store);
    if (how == Ending::Swallows)
        CHECK(drained == 1);
    else
    {
        REQUIRE_FALSE(drained.has_value());
        CHECK(std::get<Trap>(drained.error()).code == TrapCode::CannotLeave);
    }
    CHECK(rest->calls == 0);
    CHECK(queue.outstanding() == 2);
    fixture.store->lockDown();
    CHECK(queue.drain(*fixture.store) == 0);
    CHECK(rest->calls == 0);
    fixture.store.reset();
    CHECK(rest.use_count() == 1);
}

TEST_CASE("Completions.interruptEndsADrainBetweenTwoWorks")
{
    // No guest code polls between two works, so the drain does: a work that runs when the interrupt comes is
    // the last, and the rest stays posted.
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();

    class InterruptingWork final: public ICompletionWork
    {
      public:
        [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& store) noexcept override
        {
            store.coreStore().interrupter()->interrupt();
            return {};
        }
    };

    auto const rest = std::make_shared<CountingWork>();
    auto const interrupting = openRecord(queue, std::make_shared<InterruptingWork>());
    auto const after = openRecord(queue, rest);
    interrupting.post();
    after.post();
    auto const drained = queue.drain(*fixture.store);
    REQUIRE_FALSE(drained.has_value());
    CHECK(std::get<Trap>(drained.error()).code == TrapCode::Interrupted);
    CHECK(rest->calls == 0);
    CHECK(queue.hasPosted());
    // A drain with nothing to run has nothing to interrupt.
    after.release();
    CHECK_FALSE(queue.hasPosted());
    CHECK(queue.drain(*fixture.store) == 0);
}

TEST_CASE("Completions.attachmentDetachesOnEveryExit")
{
    // The scope detaches however the wait ends: a post after it leaves the record alone, and a new wait may
    // attach.
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto const handle = openRecord(queue, std::make_shared<CountingWork>());
    auto waiter = CountingWaiter {};

    auto record = WaitRecord { .waiter = &waiter };
    auto const returnsEarly = [&]() -> uint32_t {
        auto const attached = queue.attach(record);
        return 1;
    };
    CHECK(returnsEarly() == 1);
    handle.post();
    CHECK(record.state.load(std::memory_order_acquire) == WaitState::Queued);
    CHECK(waiter.unparks.load(std::memory_order_relaxed) == 0);
    CHECK(queue.drain(*fixture.store) == 1);

    /// What the throwing wait throws.
    struct WaitAbandoned: std::exception
    {
    };
    CHECK_THROWS_AS(([&] {
                        auto const attached = queue.attach(record);
                        throw WaitAbandoned {};
                    }()),
                    WaitAbandoned);
    handle.post();
    CHECK(record.state.load(std::memory_order_acquire) == WaitState::Queued);
    CHECK(waiter.unparks.load(std::memory_order_relaxed) == 0);

    // Attached again, the pending post notifies it at once.
    {
        auto const attached = queue.attach(record);
        CHECK(record.state.load(std::memory_order_acquire) == WaitState::Notified);
    }
    CHECK(queue.drain(*fixture.store) == 1);
}

TEST_CASE("Completions.releasingFromTheMiddleKeepsPostOrder")
{
    // A, B, C and D posted; C and then A released: the drain runs B and D, in post order.
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto const order = std::make_shared<std::vector<uint32_t>>();
    order->reserve(4);
    auto const a = openRecord(queue, std::make_shared<OrderedWork>(1, order));
    auto const b = openRecord(queue, std::make_shared<OrderedWork>(2, order));
    auto const c = openRecord(queue, std::make_shared<OrderedWork>(3, order));
    auto const d = openRecord(queue, std::make_shared<OrderedWork>(4, order));
    for (auto const* handle: { &a, &b, &c, &d })
        handle->post();
    c.release();
    a.release();
    CHECK(queue.drain(*fixture.store) == 2);
    CHECK(*order == std::vector<uint32_t> { 2, 4 });

    // Re-posted, the survivors link anew at the tail, in their new order.
    d.post();
    b.post();
    CHECK(queue.drain(*fixture.store) == 2);
    CHECK(*order == std::vector<uint32_t> { 2, 4, 4, 2 });
}

TEST_CASE("Completions.releasingTheDrainsLastMovesItsStopBack")
{
    // A, B, C and D posted; A's work releases D: the drain stops at C, the record before D.
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();

    /// Releases one record when it runs.
    class ReleasingWork final: public ICompletionWork
    {
      public:
        [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& /*store*/) noexcept override
        {
            ++calls;
            releasing->release();
            return {};
        }

        std::optional<CompletionHandle> releasing {};
        uint32_t calls = 0;
    };

    auto const order = std::make_shared<std::vector<uint32_t>>();
    order->reserve(4);
    auto const releasing = std::make_shared<ReleasingWork>();
    auto const a = openRecord(queue, releasing);
    auto const b = openRecord(queue, std::make_shared<OrderedWork>(2, order));
    auto const c = openRecord(queue, std::make_shared<OrderedWork>(3, order));
    releasing->releasing = openRecord(queue, std::make_shared<OrderedWork>(4, order));
    a.post();
    b.post();
    c.post();
    releasing->releasing->post();
    CHECK(queue.drain(*fixture.store) == 3);
    CHECK(*order == std::vector<uint32_t> { 2, 3 });
    CHECK(queue.drain(*fixture.store) == 0);
}

TEST_CASE("Completions.releasingTwiceDoesNothing")
{
    // A second release meets the next generation, as a stale post does: it neither counts down another
    // record, nor gives back its bytes, nor frees the slot twice, nor wakes a wait.
    auto fixture = StoreFixture {};
    auto const budget = std::make_shared<LiveBytesBudget>(HostCallBytes * 3);
    auto const queue = CompletionQueue::create(budget);
    auto const bystander = openRecord(*queue, std::make_shared<CountingWork>());
    auto const stale = openRecord(*queue, std::make_shared<CountingWork>());
    stale.release();
    stale.release();
    CHECK(queue->outstanding() == 1);
    CHECK(budget->live() == HostCallBytes);

    // The slot was freed once: two opens get two records, each of which runs its own work.
    auto const first = std::make_shared<CountingWork>();
    auto const second = std::make_shared<CountingWork>();
    auto const firstHandle = openRecord(*queue, first);
    auto const secondHandle = openRecord(*queue, second);
    firstHandle.post();
    secondHandle.post();

    // Stale still once the slot is another call's: that call's record stays posted.
    stale.release();
    CHECK(queue->outstanding() == 3);
    CHECK(budget->live() == HostCallBytes * 3);
    CHECK(queue->drain(*fixture.store) == 2);
    CHECK(first->calls == 1);
    CHECK(second->calls == 1);

    auto waiter = CountingWaiter {};
    auto record = WaitRecord { .waiter = &waiter };
    {
        auto const attached = queue->attach(record);
        stale.release();
        CHECK(record.state.load(std::memory_order_acquire) == WaitState::Queued);
        CHECK(waiter.unparks.load(std::memory_order_relaxed) == 0);
    }
    for (auto const* handle: { &bystander, &firstHandle, &secondHandle })
        handle->release();
    CHECK(queue->outstanding() == 0);
    CHECK(budget->live() == 0);
}

TEST_CASE("Completions.drainWithNoStepBudgetIsAContractViolation", "[.contract]")
{
    // A loop's drain runs host code that may call the guest, as one more invocation charging the running
    // step budget (api::Store::enterHostWork()): run outside every entry, with none running or held, it
    // would start a fresh one. Hidden: CTest runs it alone and expects the report
    // (isoline_component_contract_drain_without_step_budget).
    ReportedContractChecks const checks;
    auto fixture = StoreFixture {};
    auto const record = openRecord(fixture.store->completions(), std::make_shared<CountingWork>());
    record.post();
    std::ignore = fixture.store->scheduler().tick();
    std::puts("contract-test: the check let a drain run with no step budget");
    FAIL("a drain ran host work with no step budget without a contract violation");
}

TEST_CASE("Completions.attachingAWaitNotQueuedIsAContractViolation", "[.contract]")
{
    // Only a Queued wait may attach: one already woken would never be woken again. Hidden: CTest runs it
    // alone and expects the report (isoline_component_contract_completions_attach_not_queued).
    ReportedContractChecks const checks;
    auto fixture = StoreFixture {};
    auto waiter = CountingWaiter {};
    auto record = WaitRecord { .waiter = &waiter };
    record.state.store(WaitState::Notified, std::memory_order_relaxed);
    std::ignore = fixture.store->completions().attach(record);
    std::puts("contract-test: the check let the call through");
    FAIL("a wait not Queued was attached without a contract violation");
}

TEST_CASE("Completions.attachingToAClosedQueueIsAContractViolation", "[.contract]")
{
    // A closed queue takes no posts, so a wait attached to it would never be woken: checked. Hidden: CTest
    // runs it alone and expects the report (isoline_component_contract_completions_attach_closed).
    ReportedContractChecks const checks;
    auto const queue = CompletionQueue::create(std::make_shared<LiveBytesBudget>(HostCallBytes));
    queue->close();
    auto waiter = CountingWaiter {};
    auto record = WaitRecord { .waiter = &waiter };
    std::ignore = queue->attach(record);
    std::puts("contract-test: the check let the call through");
    FAIL("a wait was attached to a closed queue without a contract violation");
}

TEST_CASE("Completions.closingWhileAttachedIsAContractViolation", "[.contract]")
{
    // A wait attached when its queue closes would outlive it unnoticed: checked. Hidden: CTest runs it alone
    // and expects the report (isoline_component_contract_completions_close_attached).
    ReportedContractChecks const checks;
    auto const queue = CompletionQueue::create(std::make_shared<LiveBytesBudget>(HostCallBytes));
    auto waiter = CountingWaiter {};
    auto record = WaitRecord { .waiter = &waiter };
    auto const closeAttached = [&] {
        auto const attached = queue->attach(record);
        queue->close();
    };
    closeAttached();
    std::puts("contract-test: the check let the call through");
    FAIL("a queue was closed with a wait attached without a contract violation");
}

TEST_CASE("Completions.attachingTwiceIsAContractViolation", "[.contract]")
{
    // One wait at a time: a second attach while the first is in scope is checked. Hidden: CTest runs it alone
    // and expects the report (isoline_component_contract_completions_attach_twice).
    ReportedContractChecks const checks;
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto waiter = CountingWaiter {};
    auto first = WaitRecord { .waiter = &waiter };
    auto second = WaitRecord { .waiter = &waiter };
    auto const attachTwice = [&] {
        auto const attached = queue.attach(first);
        std::ignore = queue.attach(second);
    };
    attachTwice();
    std::puts("contract-test: the check let the call through");
    FAIL("a second wait was attached without a contract violation");
}

TEST_CASE("Completions.postersRaceTheDrain", "[threading]")
{
    // Posters post their own records as fast as they can while the store's thread drains: no post is lost.
    // Each poster counts its posts before posting, and each work notes the count it saw when it ran, so
    // once the posters are done, one more drain has seen every poster's last count.
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();

    /// Notes the count of posts it saw when it ran.
    class SequenceWork final: public ICompletionWork
    {
      public:
        [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& /*store*/) noexcept override
        {
            seen = posted.load(std::memory_order_acquire);
            return {};
        }

        std::atomic<uint32_t> posted { 0 }; ///< Bumped by its poster before each post.
        uint32_t seen = 0;                  ///< The count its last run saw.
    };

    constexpr auto Posters = 4U;
    auto works = std::vector<std::shared_ptr<SequenceWork>> {};
    auto handles = std::vector<CompletionHandle> {};
    for ([[maybe_unused]] auto const poster: std::views::iota(0U, Posters))
    {
        works.push_back(std::make_shared<SequenceWork>());
        handles.push_back(openRecord(queue, works.back()));
    }
    auto done = std::atomic<uint32_t> { 0 };
    {
        auto posters = std::vector<JoiningThread> {};
        for (auto const poster: std::views::iota(0U, Posters))
        {
            posters.emplace_back([&work = *works[poster], handle = handles[poster], &done] {
                auto const clock = StressClock {};
                for ([[maybe_unused]] auto const round: std::views::iota(0U, 20'000U))
                {
                    if (clock.isSpent())
                        break;
                    work.posted.fetch_add(1, std::memory_order_release);
                    handle.post();
                }
                done.fetch_add(1, std::memory_order_release);
            });
        }
        auto drained = std::size_t { 0 };
        CHECK(waitUntil([&] {
            drained += queue.drain(*fixture.store).value_or(0);
            return done.load(std::memory_order_acquire) == Posters;
        }));
        CHECK(drained > 0);
    }
    std::ignore = queue.drain(*fixture.store);
    for (auto const& work: works)
        CHECK(work->seen == work->posted.load(std::memory_order_relaxed));
    CHECK(queue.outstanding() == Posters);
}

TEST_CASE("Completions.postRacesReleaseAndReopen", "[threading]")
{
    // A poster posts the store's current record while the store releases it and reopens its slot for
    // another: a post through the released handle never runs the slot's next work, nor its own.
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto const released = std::make_shared<CountingWork>();
    auto const reopened = std::make_shared<CountingWork>();

    auto published = std::mutex {};
    auto current = std::optional<CompletionHandle> {};
    auto postedRound = std::atomic<uint32_t> { 0 };
    auto stop = std::atomic<uint32_t> { 0 };
    auto missed = 0U;
    {
        auto poster = JoiningThread { [&] {
            auto const deadline = std::chrono::steady_clock::now() + WakeDeadline;
            auto round = 0U;
            while (stop.load(std::memory_order_acquire) == 0 && std::chrono::steady_clock::now() < deadline)
            {
                auto handle = std::optional<CompletionHandle> {};
                {
                    auto const lock = std::lock_guard { published };
                    handle = current;
                    ++round;
                }
                if (handle)
                    handle->post();
                postedRound.store(round, std::memory_order_release);
            }
        } };
        auto const clock = StressClock {};
        for ([[maybe_unused]] auto const round: std::views::iota(0U, 5'000U))
        {
            if (clock.isSpent())
                break;
            auto const handle = openRecord(queue, released);
            {
                auto const lock = std::lock_guard { published };
                current = handle;
            }
            // Wait for one post through it, so that the release races the posts that follow.
            auto const seenAt = postedRound.load(std::memory_order_acquire);
            if (!waitUntil([&] { return postedRound.load(std::memory_order_acquire) > seenAt + 1; }))
                ++missed;
            handle.release();
            auto const next = openRecord(queue, reopened);
            std::ignore = queue.drain(*fixture.store);
            next.release();
        }
        stop.store(1, std::memory_order_release);
    }
    CHECK(missed == 0);
    CHECK(released->calls == 0);
    CHECK(reopened->calls == 0);
    CHECK(queue.outstanding() == 0);
}

TEST_CASE("Completions.postRacesAttachAndDetach", "[threading]")
{
    // The store's wait loop against a poster: attach, park, detach, drain, in three kinds of round.
    // - Saturated: the poster keeps posting, so a post is often pending when the wait attaches.
    // - Gated: the poster idles until the FIFO is drained, then posts once, only after the wait attached: the
    //   post takes the wake path and unparks it, every gated round.
    // - Zero deadline: the park gives up at once, so the scope ends with a saturating post racing it: the
    //   exit the scope exists for.
    // Each park with a deadline ends by a post (or one pending when it attached), never by its deadline; no
    // post leaves a record Waking past its scope, nor touches it after (the record ends with the round, which
    // ASan watches).
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto const work = std::make_shared<CountingWork>();
    auto const handle = openRecord(queue, work);
    auto waiter = CountingWaiter {};
    auto const interrupter = Interrupter {};

    /// What the poster does now.
    enum class Posting : uint8_t
    {
        Saturated, ///< Posts as fast as it can.
        Gated,     ///< Posts once each time the store's thread lets it (go).
        Stopped,   ///< Returns.
    };
    auto posting = std::atomic<Posting> { Posting::Saturated };
    auto go = std::atomic<uint32_t> { 0 };
    auto idle = std::atomic<uint32_t> { 0 };
    auto unwoken = 0U;
    auto leftWaking = 0U;
    auto drained = std::size_t { 0 };
    auto rounds = 0U;
    auto zeroDeadlineRounds = 0U;
    auto gatedRounds = 0U;
    {
        auto poster = JoiningThread { [&posting, &go, &idle, handle] {
            auto const deadline = std::chrono::steady_clock::now() + WakeDeadline;
            while (std::chrono::steady_clock::now() < deadline)
            {
                auto const now = posting.load(std::memory_order_acquire);
                if (now == Posting::Stopped)
                    return;
                if (now == Posting::Saturated || go.exchange(0, std::memory_order_acq_rel) != 0)
                    handle.post();
                else
                {
                    // Seen gated and not let go: its earlier posts are done, and it posts no more until go.
                    idle.fetch_add(1, std::memory_order_release);
                    std::this_thread::yield();
                }
            }
        } };
        constexpr auto Kinds = 3U;
        auto const clock = StressClock {};
        for (auto const round: std::views::iota(0U, 5'000U))
        {
            // Only after a round of each kind, so that a starved poster cannot leave one out.
            if (round >= Kinds && clock.isSpent())
                break;
            ++rounds;
            auto const kind = round % Kinds;
            auto const isGated = kind == 1;
            auto const isZeroDeadline = kind == 2;
            posting.store(isGated ? Posting::Gated : Posting::Saturated, std::memory_order_release);
            auto const timeout =
                isZeroDeadline ? std::chrono::nanoseconds::zero() : std::chrono::nanoseconds { WakeDeadline };
            if (isGated)
            {
                ++gatedRounds;
                auto const seen = idle.load(std::memory_order_acquire);
                REQUIRE(waitUntil([&idle, seen] { return idle.load(std::memory_order_acquire) != seen; }));
                drained += queue.drain(*fixture.store).value_or(0);
            }
            auto record = WaitRecord { .waiter = &waiter };
            {
                auto const attached = queue.attach(record);
                if (isGated)
                    go.store(1, std::memory_order_release);
                waiter.park(record, parkDeadline(steadyClock(), timeout.count()), interrupter);
            }
            auto const state = record.state.load(std::memory_order_acquire);
            if (state == WaitState::Waking)
                ++leftWaking;
            if (isZeroDeadline)
                ++zeroDeadlineRounds;
            else if (state != WaitState::Notified)
                ++unwoken;
            go.store(0, std::memory_order_release);
            drained += queue.drain(*fixture.store).value_or(0);
        }
        posting.store(Posting::Stopped, std::memory_order_release);
    }
    UNSCOPED_INFO("unparks: " << waiter.unparks.load(std::memory_order_relaxed) << " in " << rounds
                              << " rounds");
    CHECK(gatedRounds > 0);
    CHECK(waiter.unparks.load(std::memory_order_relaxed) >= gatedRounds);
    CHECK(unwoken == 0);
    CHECK(leftWaking == 0);
    // A round with a deadline drains its post; a zero-deadline round drains one only if a post landed in
    // time.
    CHECK(drained >= rounds - zeroDeadlineRounds);
    CHECK(work->calls == drained);
}

TEST_CASE("Completions.postWhileItsWorkRuns", "[threading]")
{
    // A poster posts a record while its work runs, and another record too: the running record is open again,
    // so the post links it anew, behind the other, and runs in a later drain.
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();

    /// Holds its drain until the poster has posted.
    class BlockingWork final: public ICompletionWork
    {
      public:
        [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& /*store*/) noexcept override
        {
            ++calls;
            running.release();
            if (!posted.try_acquire_for(WakeDeadline))
                ++missed;
            return {};
        }

        std::binary_semaphore running { 0 }; ///< Released when it runs.
        std::binary_semaphore posted { 0 };  ///< Released once the poster posted.
        uint32_t calls = 0;                  ///< How often it ran.
        uint32_t missed = 0;                 ///< The runs the poster did not post in time.
    };

    auto const blocking = std::make_shared<BlockingWork>();
    auto const other = std::make_shared<CountingWork>();
    auto const blockingHandle = openRecord(queue, blocking);
    auto const otherHandle = openRecord(queue, other);
    auto stop = std::atomic<uint32_t> { 0 };
    auto unexpected = 0U;
    auto rounds = 0U;
    {
        auto poster = JoiningThread { [&] {
            auto const deadline = std::chrono::steady_clock::now() + WakeDeadline;
            while (stop.load(std::memory_order_acquire) == 0 && std::chrono::steady_clock::now() < deadline)
            {
                if (!blocking->running.try_acquire_for(std::chrono::milliseconds { 10 }))
                    continue;
                blockingHandle.post();
                otherHandle.post();
                blocking->posted.release();
            }
        } };
        blockingHandle.post();
        auto const clock = StressClock {};
        for (auto const round: std::views::iota(0U, 2'000U))
        {
            if (clock.isSpent())
                break;
            ++rounds;
            // A drain that begins with the blocking record alone runs it alone, and leaves both posted (the
            // blocking one anew, and the other); one that begins with both runs both, and leaves the blocking
            // one posted again, the other's post landing while it was still posted.
            if (queue.drain(*fixture.store) != (round % 2 == 0 ? 1U : 2U))
                ++unexpected;
        }
        stop.store(1, std::memory_order_release);
    }
    CHECK(unexpected == 0);
    CHECK(blocking->missed == 0);
    CHECK(blocking->calls == rounds);
    CHECK(other->calls == rounds / 2);
}

TEST_CASE("Completions.slabGrowsUnderPosters", "[threading]")
{
    // The store's thread opens records, growing the slab outside the lock, while posters post the records
    // opened before: a post never reads the slab's structure, only its own record.
    auto fixture = StoreFixture {};
    constexpr auto Kept = 8U;
    constexpr auto Grown = 2'048U;
    auto const budget = std::make_shared<LiveBytesBudget>(HostCallBytes * (Kept + Grown));
    auto const queue = CompletionQueue::create(budget);
    auto const kept = std::make_shared<CountingWork>();
    auto const grown = std::make_shared<CountingWork>();
    auto keptHandles = std::vector<CompletionHandle> {};
    for ([[maybe_unused]] auto const index: std::views::iota(0U, Kept))
        keptHandles.push_back(openRecord(*queue, kept));

    auto stop = std::atomic<uint32_t> { 0 };
    auto grownHandles = std::vector<CompletionHandle> {};
    grownHandles.reserve(Grown);
    {
        auto posters = std::vector<JoiningThread> {};
        for ([[maybe_unused]] auto const poster: std::views::iota(0, 2))
        {
            posters.emplace_back([&stop, &keptHandles] {
                auto const deadline = std::chrono::steady_clock::now() + WakeDeadline;
                while (stop.load(std::memory_order_acquire) == 0
                       && std::chrono::steady_clock::now() < deadline)
                    for (auto const& handle: keptHandles)
                        handle.post();
            });
        }
        auto const clock = StressClock {};
        for (auto const round: std::views::iota(0U, Grown))
        {
            if (clock.isSpent())
                break;
            grownHandles.push_back(openRecord(*queue, grown));
            grownHandles.back().post();
            if (round % 64 == 63)
                std::ignore = queue->drain(*fixture.store);
        }
        std::ignore = queue->drain(*fixture.store);
        stop.store(1, std::memory_order_release);
    }
    CHECK(grown->calls == grownHandles.size());
    CHECK(queue->outstanding() == Kept + grownHandles.size());
    for (auto const& handle: grownHandles)
        handle.release();
    CHECK(queue->outstanding() == Kept);
    CHECK(budget->live() == HostCallBytes * Kept);
}

TEST_CASE("Completions.storeEndsUnderPostersThatKeepPosting", "[threading]")
{
    // Posters post before, during and after the store's end: the posts that land are released unrun with the
    // store, and the later ones do nothing.
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    auto allocator = isoline::api::HeapMemoryAllocator {};
    constexpr auto Records = 4U;
    auto unposted = 0U;
    auto unreleased = 0U;
    auto const clock = StressClock {};
    for ([[maybe_unused]] auto const round: std::views::iota(0U, 200U))
    {
        if (clock.isSpent())
            break;
        auto store = std::make_unique<ComponentStore>(engine, allocator, ComponentStoreConfig {});
        auto const work = std::make_shared<CountingWork>();
        auto handles = std::vector<CompletionHandle> {};
        for ([[maybe_unused]] auto const index: std::views::iota(0U, Records))
            handles.push_back(openRecord(store->completions(), work));
        auto posts = std::atomic<uint32_t> { 0 };
        auto stop = std::atomic<uint32_t> { 0 };
        {
            auto posters = std::vector<JoiningThread> {};
            for ([[maybe_unused]] auto const poster: std::views::iota(0, 2))
            {
                posters.emplace_back([&stop, &posts, &handles] {
                    auto const deadline = std::chrono::steady_clock::now() + WakeDeadline;
                    while (stop.load(std::memory_order_acquire) == 0
                           && std::chrono::steady_clock::now() < deadline)
                    {
                        for (auto const& handle: handles)
                            handle.post();
                        posts.fetch_add(1, std::memory_order_release);
                    }
                });
            }
            if (!waitUntil([&] { return posts.load(std::memory_order_acquire) > 2; }))
                ++unposted;
            store.reset();
            auto const after = posts.load(std::memory_order_acquire);
            if (!waitUntil([&] { return posts.load(std::memory_order_acquire) > after + 2; }))
                ++unposted;
            stop.store(1, std::memory_order_release);
        }
        if (work.use_count() != 1 || work->calls != 0)
            ++unreleased;
    }
    CHECK(unposted == 0);
    CHECK(unreleased == 0);
}

TEST_CASE("Completions.releaseFromAnotherThreadRacesOpen", "[threading]")
{
    // A work may end on a host thread and release a sibling there (ICompletionWork's thread rule), while the
    // store's thread opens records and grows the slab: the release reaches its record through its handle,
    // never through the slab, and pushes to the free list that open() pops under the lock.
    constexpr auto Rounds = 5'000U;
    auto const budget = std::make_shared<LiveBytesBudget>(uint64_t { 2 } * Rounds * HostCallBytes);
    auto const queue = CompletionQueue::create(budget);

    auto mutex = std::mutex {};
    auto pending = std::vector<CompletionHandle> {};
    auto finished = std::atomic<uint32_t> { 0 };
    auto released = std::atomic<uint32_t> { 0 };
    auto kept = std::vector<CompletionHandle> {};
    auto handedOver = 0U;
    {
        auto releaser = JoiningThread { [&] {
            auto const deadline = std::chrono::steady_clock::now() + WakeDeadline;
            while (std::chrono::steady_clock::now() < deadline)
            {
                // Read before the swap: the last hand-over happens before finished is set.
                auto const isLast = finished.load(std::memory_order_acquire) != 0;
                auto batch = std::vector<CompletionHandle> {};
                {
                    auto const lock = std::lock_guard { mutex };
                    batch.swap(pending);
                }
                for (auto const& handle: batch)
                {
                    handle.release();
                    released.fetch_add(1, std::memory_order_relaxed);
                }
                if (isLast && batch.empty())
                    break;
                std::this_thread::yield();
            }
        } };
        auto const clock = StressClock {};
        for ([[maybe_unused]] auto const round: std::views::iota(0U, Rounds))
        {
            if (clock.isSpent())
                break;
            // One record kept, so that the slab keeps growing, and one handed over: its release races the
            // next opens, a reuse of the slot it frees among them.
            kept.push_back(openRecord(*queue, std::make_shared<CountingWork>()));
            auto handle = openRecord(*queue, std::make_shared<CountingWork>());
            {
                auto const lock = std::lock_guard { mutex };
                pending.push_back(handle);
            }
            ++handedOver;
        }
        finished.store(1, std::memory_order_release);
    }
    CHECK(released.load(std::memory_order_relaxed) == handedOver);
    CHECK(queue->outstanding() == kept.size());
    for (auto const& handle: kept)
        handle.release();
    CHECK(queue->outstanding() == 0);
    CHECK(budget->live() == 0);
}

TEST_CASE("Completions.releaseAfterTheQueueIsGoneDoesNothing")
{
    // An owner that outlives the store (a member its destructor ends after the queue) may still release what
    // it holds: through the handle's weak reference, which finds the queue gone.
    auto fixture = StoreFixture {};
    auto const budget = fixture.store->liveBytes();
    auto const before = budget->live();
    auto const handle = openRecord(fixture.store->completions(), std::make_shared<CountingWork>());
    auto const queue = std::weak_ptr<CompletionQueue> { fixture.store->completions().shared_from_this() };
    fixture.store.reset();
    REQUIRE(queue.expired());
    handle.release();
    handle.post();
    CHECK(budget->live() == before);
}

TEST_CASE("Completions.releaseFromAnotherThreadWakesWaiter", "[threading]")
{
    // A host drops its completion unresolved while the store is parked on it: no post is pending, nor will
    // one come, so the release alone must end the park. Gated: the host releases only once the wait attached,
    // so every round takes the wake path, before the park or during it.
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto const budget = fixture.store->liveBytes();
    auto const before = budget->live();
    auto const work = std::make_shared<CountingWork>();
    auto waiter = CountingWaiter {};
    auto const interrupter = Interrupter {};

    auto current = std::optional<CompletionHandle> {}; // Handed over by go.
    auto go = std::binary_semaphore { 0 };
    auto stop = std::atomic<uint32_t> { 0 };
    auto rounds = 0U;
    auto unwoken = 0U;
    auto leftOver = 0U;
    {
        auto host = JoiningThread { [&] {
            auto const deadline = std::chrono::steady_clock::now() + WakeDeadline;
            while (stop.load(std::memory_order_acquire) == 0 && std::chrono::steady_clock::now() < deadline)
            {
                if (!go.try_acquire_for(std::chrono::milliseconds { 10 }))
                    continue;
                // Taken out first: the store's thread hands the next one over as soon as this one wakes it.
                auto const taken = std::exchange(current, std::nullopt);
                taken->release();
            }
        } };
        auto const clock = StressClock {};
        for (auto const round: std::views::iota(0U, 2'000U))
        {
            if (round > 0 && clock.isSpent())
                break;
            ++rounds;
            current = openRecord(queue, work);
            auto record = WaitRecord { .waiter = &waiter };
            {
                auto const attached = queue.attach(record);
                go.release();
                waiter.park(record,
                            parkDeadline(steadyClock(), std::chrono::nanoseconds { WakeDeadline }.count()),
                            interrupter);
            }
            // One round that misses its wake has waited the whole deadline: enough to fail.
            if (record.state.load(std::memory_order_acquire) != WaitState::Notified)
            {
                ++unwoken;
                break;
            }
            // What the woken wait looks at: nothing is outstanding, and the record's bytes are back.
            if (queue.outstanding() != 0 || budget->live() != before)
                ++leftOver;
        }
        stop.store(1, std::memory_order_release);
    }
    CHECK(unwoken == 0);
    CHECK(leftOver == 0);
    CHECK(waiter.unparks.load(std::memory_order_relaxed) == rounds);
    CHECK(queue.drain(*fixture.store) == 0);
    CHECK(work->calls == 0);
}

TEST_CASE("Completions.twoReleasersRaceForOneRecord", "[threading]")
{
    // The store's thread (a task's end, a cancel) and a host thread (its work's end) both release a record:
    // one of them does, the other does nothing. A bystander's record shows a count or bytes given back twice.
    auto const budget = std::make_shared<LiveBytesBudget>(HostCallBytes * 2);
    auto const queue = CompletionQueue::create(budget);
    auto const bystander = openRecord(*queue, std::make_shared<CountingWork>());

    auto current = std::optional<CompletionHandle> {}; // Handed over by opened.
    auto opened = std::atomic<uint32_t> { 0 };         // The rounds opened.
    auto releasing = std::atomic<uint32_t> { 0 };      // The rounds whose release the host began.
    auto released = std::atomic<uint32_t> { 0 };       // The rounds whose release the host ended.
    auto stop = std::atomic<uint32_t> { 0 };
    auto missed = 0U;
    auto miscounted = 0U;
    {
        auto host = JoiningThread { [&] {
            auto const deadline = std::chrono::steady_clock::now() + WakeDeadline;
            auto seen = 0U;
            while (stop.load(std::memory_order_acquire) == 0 && std::chrono::steady_clock::now() < deadline)
            {
                if (opened.load(std::memory_order_acquire) == seen)
                    continue;
                ++seen;
                releasing.store(seen, std::memory_order_release);
                current->release();
                released.store(seen, std::memory_order_release);
            }
        } };
        auto const clock = StressClock {};
        for (auto const round: std::views::iota(1U, 20'000U))
        {
            if (round > 2 && clock.isSpent())
                break;
            current = openRecord(*queue, std::make_shared<CountingWork>());
            auto const handle = *current;
            // Every other round posted, so that the release that loses finds nothing to unlink either.
            if (round % 4 < 2)
                handle.post();
            opened.store(round, std::memory_order_release);
            // Every other round waits for the host to begin, so that neither always comes first.
            auto const began = [&] {
                return releasing.load(std::memory_order_acquire) == round;
            };
            if (round % 2 == 0 && !waitUntil(began))
                ++missed;
            handle.release();
            if (!waitUntil([&] { return released.load(std::memory_order_acquire) == round; }))
            {
                ++missed;
                break;
            }
            if (queue->outstanding() != 1 || budget->live() != HostCallBytes)
                ++miscounted;
        }
        stop.store(1, std::memory_order_release);
    }
    CHECK(missed == 0);
    CHECK(miscounted == 0);
    bystander.release();
    CHECK(queue->outstanding() == 0);
    CHECK(budget->live() == 0);
}

TEST_CASE("Completions.staleReleaseRacesTheReopenedSlot", "[threading]")
{
    // The store released a call's record and opens the next in its slot while the host's late release of the
    // old one arrives: the new record stays open and charged, whichever side takes the lock first.
    auto const budget = std::make_shared<LiveBytesBudget>(HostCallBytes);
    auto const queue = CompletionQueue::create(budget);

    auto current = std::optional<CompletionHandle> {}; // Handed over by opened.
    auto opened = std::atomic<uint32_t> { 0 };         // The rounds whose stale handle is ready.
    auto released = std::atomic<uint32_t> { 0 };       // The rounds whose late release the host ended.
    auto stop = std::atomic<uint32_t> { 0 };
    auto missed = 0U;
    auto lost = 0U;
    {
        auto host = JoiningThread { [&] {
            auto const deadline = std::chrono::steady_clock::now() + WakeDeadline;
            auto seen = 0U;
            while (stop.load(std::memory_order_acquire) == 0 && std::chrono::steady_clock::now() < deadline)
            {
                if (opened.load(std::memory_order_acquire) == seen)
                    continue;
                ++seen;
                current->release();
                released.store(seen, std::memory_order_release);
            }
        } };
        auto const clock = StressClock {};
        for (auto const round: std::views::iota(1U, 20'000U))
        {
            if (round > 2 && clock.isSpent())
                break;
            current = openRecord(*queue, std::make_shared<CountingWork>());
            auto const stale = *current;
            opened.store(round, std::memory_order_release);
            stale.release();
            // The budget holds one record, so this takes the slot just freed, beside the host's release.
            auto const work = std::make_shared<CountingWork>();
            auto const reopened = openRecord(*queue, work);
            if (!waitUntil([&] { return released.load(std::memory_order_acquire) == round; }))
            {
                ++missed;
                break;
            }
            if (queue->outstanding() != 1 || budget->live() != HostCallBytes || work.use_count() != 2)
                ++lost;
            reopened.release();
        }
        stop.store(1, std::memory_order_release);
    }
    CHECK(missed == 0);
    CHECK(lost == 0);
    CHECK(queue->outstanding() == 0);
    CHECK(budget->live() == 0);
}

TEST_CASE("Completions.releaseFromAnotherThreadRacesDrain", "[threading]")
{
    // A host releases a posted record while the store's thread drains: the drain skips it or runs it once,
    // runs every other record once, in post order, and stops. The record is the drain's last in every other
    // round, whose release moves the drain's stop back (unlinkLocked()).
    constexpr auto Records = 8U;

    /// How the host's release meets the drain.
    enum class Meeting : uint8_t
    {
        Within, ///< While the first work runs, which waits it out: the record never runs.
        Beside, ///< Let go by the first work, which does not wait.
        Ahead,  ///< Let go just before the drain begins.
    };
    constexpr auto Meetings = 3U;

    /// What the rounds share between the store's thread and the host's.
    struct Round
    {
        std::atomic<uint32_t> go { 0 };       ///< The rounds whose release the host was let begin.
        std::atomic<uint32_t> released { 0 }; ///< The rounds whose release the host ended.
        uint32_t number = 0;                  ///< The round; the store's thread's.
        Meeting meeting = Meeting::Within;    ///< Its meeting; the store's thread's.
        uint32_t missed = 0;                  ///< The releases that did not end in time.

        /// Waits for the round's release to end.
        void awaitRelease()
        {
            if (!waitUntil([this] { return released.load(std::memory_order_acquire) == number; }))
                ++missed;
        }
    };

    /// The first record's work: lets the host go, and waits its release out when they meet Within.
    class LettingGoWork final: public ICompletionWork
    {
      public:
        LettingGoWork(Round& round, std::shared_ptr<std::vector<uint32_t>> order):
            _round { round }, _order { std::move(order) }
        {
        }

        [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& /*store*/) noexcept override
        {
            _order->push_back(0);
            if (_round.meeting == Meeting::Ahead)
                return {};
            _round.go.store(_round.number, std::memory_order_release);
            if (_round.meeting == Meeting::Within)
                _round.awaitRelease();
            return {};
        }

      private:
        Round& _round;
        std::shared_ptr<std::vector<uint32_t>> _order;
    };

    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto shared = Round {};
    auto const order = std::make_shared<std::vector<uint32_t>>();
    order->reserve(Records);
    auto handles = std::vector<CompletionHandle> {};
    handles.push_back(openRecord(queue, std::make_shared<LettingGoWork>(shared, order)));
    for (auto const id: std::views::iota(1U, Records))
        handles.push_back(openRecord(queue, std::make_shared<OrderedWork>(id, order)));

    auto victim = handles.back(); // Handed over by Round::go.
    auto stop = std::atomic<uint32_t> { 0 };
    auto misordered = 0U;
    auto leftPosted = 0U;
    auto miscounted = 0U;
    {
        auto host = JoiningThread { [&] {
            auto const deadline = std::chrono::steady_clock::now() + WakeDeadline;
            auto seen = 0U;
            while (stop.load(std::memory_order_acquire) == 0 && std::chrono::steady_clock::now() < deadline)
            {
                if (shared.go.load(std::memory_order_acquire) == seen)
                    continue;
                ++seen;
                victim.release();
                shared.released.store(seen, std::memory_order_release);
            }
        } };
        auto const clock = StressClock {};
        for (auto const round: std::views::iota(1U, 10'000U))
        {
            // Only after each meeting met the drain's last record and another one.
            if (round > Meetings * 2 && clock.isSpent())
                break;
            auto const released = round % 2 == 0 ? Records - 1 : 1 + (round % (Records - 2));
            shared.number = round;
            shared.meeting = static_cast<Meeting>(round % Meetings);
            victim = handles[released];
            order->clear();
            for (auto const& handle: handles)
                handle.post();
            if (shared.meeting == Meeting::Ahead)
                shared.go.store(round, std::memory_order_release);
            auto const drained = queue.drain(*fixture.store);
            shared.awaitRelease();
            if (shared.missed != 0)
                break;

            auto expected = std::vector<uint32_t> {};
            for (auto const id: std::views::iota(0U, Records))
                if (id != released || (shared.meeting != Meeting::Within && drained == Records))
                    expected.push_back(id);
            if (*order != expected || drained != expected.size())
                ++misordered;
            if (queue.drain(*fixture.store) != 0)
                ++leftPosted;
            if (queue.outstanding() != Records - 1)
                ++miscounted;
            handles[released] = openRecord(queue, std::make_shared<OrderedWork>(released, order));
        }
        stop.store(1, std::memory_order_release);
    }
    CHECK(shared.missed == 0);
    CHECK(misordered == 0);
    CHECK(leftPosted == 0);
    CHECK(miscounted == 0);
}

TEST_CASE("Completions.releaseDoesNotWaitOutItsRunningWork", "[threading]")
{
    // A drain has popped the record and runs its work when a host releases it: the release returns at once,
    // the work still running, kept alive by the drain (CompletionHandle::release()).
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();

    /// What the work notes, past its own end.
    struct Noted
    {
        std::binary_semaphore running { 0 };  ///< Released when the work runs.
        std::binary_semaphore released { 0 }; ///< Released once the host's release returned.
        uint32_t missed = 0;                  ///< The releases that did not return while the work ran.
        uint32_t ends = 0;                    ///< How often a work ended.
        uint32_t endsWhileRunning = 0;        ///< The works ended before their run did.
    };

    /// Runs until the host's release returned.
    class RunningWork final: public ICompletionWork
    {
      public:
        explicit RunningWork(Noted& noted): _noted { noted } {}
        RunningWork(RunningWork const&) = delete;
        RunningWork& operator=(RunningWork const&) = delete;
        RunningWork(RunningWork&&) = delete;
        RunningWork& operator=(RunningWork&&) = delete;
        ~RunningWork() override { ++_noted.ends; }

        [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& /*store*/) noexcept override
        {
            _noted.running.release();
            if (!_noted.released.try_acquire_for(WakeDeadline))
                ++_noted.missed;
            _noted.endsWhileRunning = _noted.ends;
            return {};
        }

      private:
        Noted& _noted;
    };

    auto noted = Noted {};
    auto const handle = openRecord(queue, std::make_shared<RunningWork>(noted));
    handle.post();
    auto neverRan = std::atomic<uint32_t> { 0 };
    {
        auto host = JoiningThread { [&] {
            if (!noted.running.try_acquire_for(WakeDeadline))
                neverRan.store(1, std::memory_order_relaxed);
            handle.release();
            noted.released.release();
        } };
        CHECK(queue.drain(*fixture.store) == 1);
    }
    CHECK(neverRan.load(std::memory_order_relaxed) == 0);
    CHECK(noted.missed == 0);
    CHECK(noted.endsWhileRunning == 0);
    CHECK(noted.ends == 1);
    CHECK(queue.outstanding() == 0);
}

TEST_CASE("Completions.workMayEndOnAHostThreadAfterItsStore", "[threading]")
{
    // A host thread holds a work's last reference past its store's end: the work's end may still use its
    // handles, which do nothing, and give back bytes it charged to the store's budget, which it shares.
    auto fixture = StoreFixture {};
    auto const budget = fixture.store->liveBytes();
    auto const before = budget->live();
    constexpr auto ResultBytes = uint64_t { 64 };

    /// Holds charged bytes and a sibling's handle until it ends.
    class HoldingWork final: public ICompletionWork
    {
      public:
        HoldingWork(std::shared_ptr<LiveBytesBudget> budget, CompletionHandle sibling):
            _budget { std::move(budget) }, _sibling { std::move(sibling) }
        {
        }
        HoldingWork(HoldingWork const&) = delete;
        HoldingWork& operator=(HoldingWork const&) = delete;
        HoldingWork(HoldingWork&&) = delete;
        HoldingWork& operator=(HoldingWork&&) = delete;
        ~HoldingWork() override
        {
            _sibling.post();
            _sibling.release();
            _budget->release(ResultBytes);
        }

        [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& /*store*/) noexcept override
        {
            return {};
        }

      private:
        std::shared_ptr<LiveBytesBudget> _budget;
        CompletionHandle _sibling;
    };

    auto const sibling = openRecord(fixture.store->completions(), std::make_shared<CountingWork>());
    REQUIRE(budget->charge(ResultBytes).has_value());
    auto work = std::make_shared<HoldingWork>(budget, sibling);
    std::ignore = openRecord(fixture.store->completions(), work);
    fixture.store.reset();
    CHECK(budget->live() == before + ResultBytes);
    {
        auto host = JoiningThread { [last = std::move(work)]() mutable { last.reset(); } };
    }
    CHECK(budget->live() == before);
}
