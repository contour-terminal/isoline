// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <latch>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <semaphore>
#include <thread>
#include <tuple>
#include <utility>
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

using isoline::component::canonical::LiveBytesBudget;
using isoline::component::canonical::TrapCode;
using isoline::component::runtime::CompletionHandle;
using isoline::component::runtime::CompletionQueue;
using isoline::component::runtime::ComponentStore;
using isoline::component::runtime::ComponentStoreConfig;
using isoline::component::runtime::HostCallBytes;
using isoline::component::runtime::ICompletionWork;
using isoline::runtime::ConditionWaiter;
using isoline::runtime::Interrupter;
using isoline::runtime::parkDeadline;
using isoline::runtime::steadyClock;
using isoline::runtime::WaitRecord;
using isoline::runtime::WaitState;
using isoline::runtime::testing::ReportedContractChecks;

namespace
{

/// The longest a test waits for a wake before it fails: far past the 10 ms a post is delayed by.
constexpr auto WakeDeadline = std::chrono::seconds { 10 };

/// A completion's work that counts how often it ran.
class CountingWork final: public ICompletionWork
{
  public:
    void complete(ComponentStore& /*store*/) noexcept override { ++calls; }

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

    void complete(ComponentStore& /*store*/) noexcept override { _order->push_back(_id); }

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
        auto poster = std::jthread { [handle] {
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
    queue.release(handle);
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
        void complete(ComponentStore& /*store*/) noexcept override
        {
            ++calls;
            handle->post();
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
    queue.release(*work->handle);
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
    queue.release(droppedHandle);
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
    queue->release(first);
    CHECK(budget->live() == HostCallBytes);
    [[maybe_unused]] auto const third = openRecord(*queue, std::make_shared<CountingWork>());
    CHECK(budget->live() == HostCallBytes * 2);
}

TEST_CASE("Completions.staleHandleMissesTheReusedSlot")
{
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto const first = openRecord(queue, std::make_shared<CountingWork>());
    queue.release(first);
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
        void complete(ComponentStore& store) noexcept override
        {
            ++calls;
            store.completions().release(*releasing);
            posting->post();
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
            auto poster = std::jthread { [&start, handle] {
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
        explicit ReleasingWork(std::shared_ptr<CompletionQueue> queue): _queue { std::move(queue) } {}
        ReleasingWork(ReleasingWork const&) = delete;
        ReleasingWork& operator=(ReleasingWork const&) = delete;
        ReleasingWork(ReleasingWork&&) = delete;
        ReleasingWork& operator=(ReleasingWork&&) = delete;
        ~ReleasingWork() override
        {
            if (sibling)
                _queue->release(*sibling);
        }
        void complete(ComponentStore& /*store*/) noexcept override {}

        std::optional<CompletionHandle> sibling {}; ///< The record it releases at its end.

      private:
        std::shared_ptr<CompletionQueue> _queue;
    };

    auto const budget = fixture.store->liveBytes();
    auto const before = budget->live();
    auto work = std::make_shared<ReleasingWork>(queue.shared_from_this());
    std::ignore = openRecord(queue, work);
    work->sibling = openRecord(queue, std::make_shared<CountingWork>());
    work.reset();

    fixture.store.reset();
    CHECK(budget->live() == before);
}

TEST_CASE("Completions.drainFromTheOnlyWorkIsAContractViolation", "[.contract]")
{
    // A drain from a work is checked whichever record the work runs for: here the drain's only one, which the
    // drain has already popped when the work runs. Hidden: CTest runs it alone and expects the report
    // (isoline_component_contract_completions_nested_drain).
    ReportedContractChecks const checks;
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();

    /// Drains its own queue.
    class DrainingWork final: public ICompletionWork
    {
      public:
        void complete(ComponentStore& store) noexcept override
        {
            std::ignore = store.completions().drain(store);
        }
    };

    auto const handle = openRecord(queue, std::make_shared<DrainingWork>());
    handle.post();
    std::ignore = queue.drain(*fixture.store);
    // The sentinel isoline_add_contract_test() fails the run on, where the call went through.
    std::puts("contract-test: the check let the call through");
    FAIL("a drain from a work ran without a contract violation");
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
    struct WaitAbandoned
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
    queue.release(c);
    queue.release(a);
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
        void complete(ComponentStore& store) noexcept override
        {
            ++calls;
            store.completions().release(*releasing);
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

TEST_CASE("Completions.releasingAForeignHandleIsAContractViolation", "[.contract]")
{
    // A handle belongs to the queue that opened it: releasing it through another is checked. Hidden: CTest
    // runs it alone and expects the report (isoline_component_contract_completions_foreign_release).
    ReportedContractChecks const checks;
    auto fixture = StoreFixture {};
    auto const other = CompletionQueue::create(std::make_shared<LiveBytesBudget>(HostCallBytes));
    auto const foreign = openRecord(*other, std::make_shared<CountingWork>());
    fixture.store->completions().release(foreign);
    std::puts("contract-test: the check let the call through");
    FAIL("a foreign handle was released without a contract violation");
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
        void complete(ComponentStore& /*store*/) noexcept override
        {
            seen = posted.load(std::memory_order_acquire);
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
        auto posters = std::vector<std::jthread> {};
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
            drained += queue.drain(*fixture.store);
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
        auto poster = std::jthread { [&] {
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
            queue.release(handle);
            auto const next = openRecord(queue, reopened);
            std::ignore = queue.drain(*fixture.store);
            queue.release(next);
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
    // The store's wait loop against a poster that keeps posting: attach, park, detach, drain. Each park is
    // ended by a post (or by one pending when it attached), never by its deadline, and no post touches a
    // wait's record once its scope ended (the record ends with the round, which ASan watches).
    auto fixture = StoreFixture {};
    auto& queue = fixture.store->completions();
    auto const work = std::make_shared<CountingWork>();
    auto const handle = openRecord(queue, work);
    auto waiter = CountingWaiter {};
    auto const interrupter = Interrupter {};

    auto stop = std::atomic<uint32_t> { 0 };
    auto unwoken = 0U;
    auto drained = std::size_t { 0 };
    auto rounds = 0U;
    {
        auto poster = std::jthread { [&stop, handle] {
            auto const deadline = std::chrono::steady_clock::now() + WakeDeadline;
            while (stop.load(std::memory_order_acquire) == 0 && std::chrono::steady_clock::now() < deadline)
                handle.post();
        } };
        auto const clock = StressClock {};
        for ([[maybe_unused]] auto const round: std::views::iota(0U, 5'000U))
        {
            if (clock.isSpent())
                break;
            ++rounds;
            auto record = WaitRecord { .waiter = &waiter };
            {
                auto const attached = queue.attach(record);
                waiter.park(record,
                            parkDeadline(steadyClock(), std::chrono::nanoseconds { WakeDeadline }.count()),
                            interrupter);
            }
            if (record.state.load(std::memory_order_acquire) != WaitState::Notified)
                ++unwoken;
            drained += queue.drain(*fixture.store);
        }
        stop.store(1, std::memory_order_release);
    }
    CHECK(unwoken == 0);
    CHECK(drained == rounds);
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
        void complete(ComponentStore& /*store*/) noexcept override
        {
            ++calls;
            running.release();
            if (!posted.try_acquire_for(WakeDeadline))
                ++missed;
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
        auto poster = std::jthread { [&] {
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
        auto posters = std::vector<std::jthread> {};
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
        queue->release(handle);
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
            auto posters = std::vector<std::jthread> {};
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
