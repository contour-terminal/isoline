// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <latch>
#include <memory>
#include <optional>
#include <ranges>
#include <thread>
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
    queue.attach(&record);
    auto const parkedAt = std::chrono::steady_clock::now();
    {
        auto poster = std::jthread { [handle] {
            std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
            handle.post();
        } };
        waiter.park(record,
                    parkDeadline(steadyClock(), std::chrono::nanoseconds { WakeDeadline }.count()),
                    interrupter);
    }
    auto const parked = std::chrono::steady_clock::now() - parkedAt;
    queue.attach(nullptr);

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

    /// Notes the order the records ran in.
    class OrderedWork final: public ICompletionWork
    {
      public:
        OrderedWork(uint32_t id, std::shared_ptr<std::vector<uint32_t>> order):
            _id { id }, _order { std::move(order) }
        {
        }
        void complete(ComponentStore& /*store*/) noexcept override { _order->push_back(_id); }

      private:
        uint32_t _id;
        std::shared_ptr<std::vector<uint32_t>> _order;
    };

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
    queue.attach(&record);
    queue.attach(nullptr);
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
