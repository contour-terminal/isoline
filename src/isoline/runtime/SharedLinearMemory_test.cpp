// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <future>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/ReservedSharedMemoryAllocator.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/testing/SharedMemoryAllocators.hpp>

using isoline::binary::AddressType;
using isoline::binary::MemoryType;
using isoline::binary::Sharing;
using isoline::runtime::BoundsCheck;
using isoline::runtime::HeapMemoryAllocator;
using isoline::runtime::ISharedMemoryReservation;
using isoline::runtime::Limit;
using isoline::runtime::limitValue;
using isoline::runtime::MaximumClamp;
using isoline::runtime::Memory32IndexBytes;
using isoline::runtime::Refusal;
using isoline::runtime::reservationBytes;
using isoline::runtime::reservedSharedMemoryAllocator;
using isoline::runtime::SharedBoundsStrategy;
using isoline::runtime::sharedBoundsStrategyFor;
using isoline::runtime::SharedLinearMemory;
using isoline::runtime::SharedMemoryLimit;
using isoline::runtime::SharedMemoryLimitTable;
using isoline::runtime::SharedMemoryOptions;
using isoline::runtime::SharedReservationAlignment;
using isoline::runtime::Store;
using isoline::runtime::StoreLimits;
using isoline::runtime::StoreServices;
using isoline::runtime::testing::BlockingSharedMemoryAllocator;
using isoline::runtime::testing::CommitCappedSharedMemoryAllocator;
using isoline::runtime::testing::RecordingSharedMemoryAllocator;

namespace
{

/// The default page size, 64 KiB.
constexpr auto PageBytes = uint64_t { 1 } << 16;

/// How long a test waits for another thread before it fails.
constexpr auto Deadline = std::chrono::seconds { 30 };

/// A shared memory32 type of @p min to @p max pages.
MemoryType sharedType(uint64_t min, uint64_t max)
{
    return MemoryType { .limits = { .min = min, .max = max, .addressType = AddressType::I32 },
                        .pageSizeLog2 = isoline::binary::DefaultPageSizeLog2,
                        .sharing = Sharing::Shared };
}

/// A shared memory of @p type with an unbounded budget, explicitly checked, through @p allocator.
std::shared_ptr<SharedLinearMemory> makeShared(MemoryType const& type,
                                               isoline::runtime::ISharedMemoryAllocator& allocator)
{
    auto memory = SharedLinearMemory::create(type,
                                             std::numeric_limits<uint64_t>::max(),
                                             SharedBoundsStrategy {},
                                             SharedMemoryOptions {},
                                             allocator);
    REQUIRE(memory.has_value());
    return *memory;
}

/// The system's shared memory allocator, whose reservations start @p offset bytes past the system's: an
/// embedder's reservation whose base misses SharedReservationAlignment.
class OffsetSharedMemoryAllocator final: public isoline::runtime::ISharedMemoryAllocator
{
  public:
    /// @param offset How far past the system's base each reservation starts.
    explicit OffsetSharedMemoryAllocator(uint64_t offset) noexcept: _offset { offset } {}

    [[nodiscard]] uint64_t reservableBytes() const noexcept override
    {
        return reservedSharedMemoryAllocator().reservableBytes();
    }

    [[nodiscard]] std::expected<std::unique_ptr<ISharedMemoryReservation>, Refusal> reserve(
        uint64_t bytes) noexcept override
    {
        return reservedSharedMemoryAllocator()
            .reserve(bytes + _offset)
            .transform([this](std::unique_ptr<ISharedMemoryReservation> inner)
                           -> std::unique_ptr<ISharedMemoryReservation> {
                return std::make_unique<Reservation>(_offset, std::move(inner));
            });
    }

  private:
    /// A reservation @p offset bytes into another.
    class Reservation final: public ISharedMemoryReservation
    {
      public:
        Reservation(uint64_t offset, std::unique_ptr<ISharedMemoryReservation> inner) noexcept:
            _offset { offset }, _inner { std::move(inner) }
        {
        }

        [[nodiscard]] std::byte* base() const noexcept override { return _inner->base() + _offset; }

        [[nodiscard]] uint64_t reservedBytes() const noexcept override
        {
            return _inner->reservedBytes() - _offset;
        }

        [[nodiscard]] std::expected<void, Refusal> commit(uint64_t bytes) noexcept override
        {
            return _inner->commit(bytes + _offset);
        }

      private:
        uint64_t _offset;
        std::unique_ptr<ISharedMemoryReservation> _inner;
    };

    uint64_t _offset;
};

/// Whether the @p count bytes of @p memory from @p offset on are all zero, read through its primitives.
bool zeroed(SharedLinearMemory const& memory, uint64_t offset, std::size_t count)
{
    auto bytes = std::vector<std::byte>(count, std::byte { 0xFF });
    memory.read(offset, bytes);
    return std::ranges::all_of(bytes, [](std::byte value) { return value == std::byte { 0 }; });
}

} // namespace

TEST_CASE("SharedLinearMemory.baseNeverMoves")
{
    auto memory = makeShared(sharedType(1, 16), reservedSharedMemoryAllocator());
    auto* const base = memory->base();
    CHECK(memory->sizeBytes() == PageBytes);
    CHECK(memory->effectiveMaximumPages() == 16);
    CHECK(memory->maximumClamp() == MaximumClamp::None);
    CHECK(memory->options().maxWaiters == SharedMemoryOptions {}.maxWaiters);
    for (auto const pages: std::views::iota(uint64_t { 1 }, uint64_t { 16 }))
    {
        auto const grown = memory->grow(1);
        REQUIRE(grown.has_value());
        CHECK(*grown == pages);
        CHECK(memory->base() == base);
        // The page just committed is readable, writable and zeroed.
        CHECK(zeroed(*memory, pages * PageBytes, PageBytes));
        auto const marker = std::array { std::byte { 0x5A } };
        memory->write(pages * PageBytes, marker);
    }
    CHECK(memory->sizeBytes() == 16 * PageBytes);
    // The view's bytes are the length, read as every reader does: atomically (D4).
    CHECK(isoline::runtime::AtomicCell::load<std::memory_order_relaxed, uint64_t>(
              reinterpret_cast<std::byte const*>(&memory->view().bytes))
          == 16 * PageBytes);
    // Past its maximum: refused, and nothing changes.
    auto const past = memory->grow(1);
    REQUIRE_FALSE(past.has_value());
    CHECK(past.error() == Refusal::TypeMaximum);
    CHECK(memory->base() == base);
    CHECK(memory->sizeBytes() == 16 * PageBytes);
    // Growing by nothing reports the size and changes nothing.
    auto const none = memory->grow(0);
    REQUIRE(none.has_value());
    CHECK(*none == 16);
}

TEST_CASE("SharedLinearMemory.concurrentGrowsSerialize", "[threading]")
{
    // Eight agents grow one memory by a page each at once: every grow is serialized under the memory's lock,
    // so each sees a distinct old size and none is lost.
    static constexpr auto Agents = 8;
    auto memory = makeShared(sharedType(1, Agents + 1), reservedSharedMemoryAllocator());
    auto start = std::atomic<bool> { false };
    auto agents = std::vector<std::future<std::optional<uint64_t>>> {};
    for (auto const agent: std::views::iota(0, Agents))
    {
        static_cast<void>(agent);
        agents.push_back(std::async(std::launch::async, [&memory, &start]() -> std::optional<uint64_t> {
            while (!start.load(std::memory_order_acquire))
                std::this_thread::yield();
            auto const grown = memory->grow(1);
            return grown.has_value() ? std::optional { *grown } : std::nullopt;
        }));
    }
    start.store(true, std::memory_order_release);
    auto oldSizes = std::set<uint64_t> {};
    for (auto& agent: agents)
    {
        REQUIRE(agent.wait_for(Deadline) == std::future_status::ready);
        auto const old = agent.get();
        REQUIRE(old.has_value());
        oldSizes.insert(*old);
    }
    // A permutation of 1 to 8: every old size once.
    CHECK(oldSizes == std::set<uint64_t> { 1, 2, 3, 4, 5, 6, 7, 8 });
    CHECK(memory->sizeBytes() == (Agents + 1) * PageBytes);
}

TEST_CASE("SharedLinearMemory.growPublishesAfterCommit", "[threading]")
{
    // A grow commits, then publishes. The allocator holds the commit on a latch while a reader polls the
    // length: the reader must see the old length for as long as the commit is held, and once it sees the new
    // one, its page reads as zeros, never faulting.
    auto allocator = BlockingSharedMemoryAllocator {};
    auto memory = makeShared(sharedType(1, 2), allocator);
    allocator.arm();

    auto polls = std::atomic<uint64_t> { 0 };
    auto reader = std::async(std::launch::async, [&] {
        auto const until = std::chrono::steady_clock::now() + Deadline;
        while (std::chrono::steady_clock::now() < until)
        {
            polls.fetch_add(1, std::memory_order_relaxed);
            if (memory->relaxedSizeBytes() > PageBytes)
            {
                // Seen published: the commit must have returned. Only then is the page touched, so a length
                // published early fails here instead of faulting.
                auto const latch = allocator.latch();
                if (latch != BlockingSharedMemoryAllocator::Latch::Released)
                    return std::string_view { "the new length was published while the commit was held" };
                return zeroed(*memory, PageBytes, PageBytes)
                           ? std::string_view {}
                           : std::string_view { "the new page is not zeroed" };
            }
        }
        return std::string_view { "the new length was never published" };
    });
    auto grower = std::async(std::launch::async, [&] { return memory->grow(1); });

    REQUIRE(allocator.awaitHeld(std::chrono::duration_cast<std::chrono::milliseconds>(Deadline)));
    // Let the reader poll through the held window before the commit goes on.
    auto const until = std::chrono::steady_clock::now() + Deadline;
    while (polls.load(std::memory_order_relaxed) < 10'000 && std::chrono::steady_clock::now() < until)
        std::this_thread::yield();
    CHECK(memory->sizeBytes() == PageBytes);
    allocator.release();

    REQUIRE(grower.wait_for(Deadline) == std::future_status::ready);
    auto const grown = grower.get();
    REQUIRE(grown.has_value());
    CHECK(*grown == 1);
    REQUIRE(reader.wait_for(Deadline) == std::future_status::ready);
    auto const failure = reader.get();
    INFO(failure);
    CHECK(failure.empty());
    CHECK(memory->sizeBytes() == 2 * PageBytes);
}

TEST_CASE("SharedLinearMemory.maximumClampedToRemainingBudget")
{
    // A guest declaring 65,536 pages against a budget of ten: created, its maximum clamped to the budget, and
    // a grow past the clamp refused as a limit (memory.grow returns -1).
    auto const type = sharedType(1, 65'536);
    auto memory = SharedLinearMemory::create(type,
                                             (10 * PageBytes) + 100,
                                             SharedBoundsStrategy {},
                                             SharedMemoryOptions {},
                                             reservedSharedMemoryAllocator());
    REQUIRE(memory.has_value());
    CHECK((*memory)->effectiveMaximumPages() == 10);
    CHECK((*memory)->maximumClamp() == MaximumClamp::Budget);
    CHECK((*memory)->type().limits.max == 65'536);
    REQUIRE((*memory)->grow(9).has_value());
    auto const past = (*memory)->grow(1);
    REQUIRE_FALSE(past.has_value());
    CHECK(past.error() == Refusal::Limit);

    SECTION("options.maxBytes is not the budget")
    {
        // The budget is the creator's to pass (D4): options.maxBytes caps an embedder-created memory as the
        // embedder's budget, and a store passes what is left of its own.
        auto uncapped = SharedLinearMemory::create(type,
                                                   std::numeric_limits<uint64_t>::max(),
                                                   SharedBoundsStrategy {},
                                                   SharedMemoryOptions { .maxBytes = 3 * PageBytes },
                                                   reservedSharedMemoryAllocator());
        REQUIRE(uncapped.has_value());
        CHECK((*uncapped)->effectiveMaximumPages() == 65'536);
        CHECK((*uncapped)->maximumClamp() == MaximumClamp::None);
    }

    SECTION("a budget below the minimum refuses it as a limit")
    {
        auto refused = SharedLinearMemory::create(sharedType(4, 8),
                                                  3 * PageBytes,
                                                  SharedBoundsStrategy {},
                                                  SharedMemoryOptions {},
                                                  reservedSharedMemoryAllocator());
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error() == Refusal::Limit);
    }

    SECTION("the defining store is charged the clamp, and notes it")
    {
        auto allocator = HeapMemoryAllocator {};
        auto limits = StoreLimits {};
        limits.maxMemoryBytes = 16 * PageBytes;
        auto store = Store { limits, StoreServices { .allocator = allocator } };
        auto const address = store.addMemory(type);
        REQUIRE(address.has_value());
        CHECK(store.memory(*address).shared()->effectiveMaximumPages() == 16);
        CHECK(store.used(Limit::MemoryBytes) == 16 * PageBytes);
        CHECK(store.growthRecord().sharedMaximum() == MaximumClamp::Budget);
    }
}

TEST_CASE("SharedLinearMemory.maximumClampedToReservable")
{
    // A host that can reserve five pages and the tail (a FreeBSD-like address-space cap): the maximum is
    // clamped to it, and a grow past it refused as out of host memory.
    auto allocator = RecordingSharedMemoryAllocator { (5 * PageBytes) + isoline::runtime::MaxAccessWidth };
    auto memory = SharedLinearMemory::create(sharedType(1, 100),
                                             std::numeric_limits<uint64_t>::max(),
                                             SharedBoundsStrategy {},
                                             SharedMemoryOptions {},
                                             allocator);
    REQUIRE(memory.has_value());
    CHECK((*memory)->effectiveMaximumPages() == 5);
    CHECK((*memory)->maximumClamp() == MaximumClamp::Reservable);
    REQUIRE((*memory)->grow(4).has_value());
    auto const past = (*memory)->grow(1);
    REQUIRE_FALSE(past.has_value());
    CHECK(past.error() == Refusal::HostMemory);

    SECTION("a minimum past the cap is refused as out of host memory")
    {
        auto refused = SharedLinearMemory::create(sharedType(6, 100),
                                                  std::numeric_limits<uint64_t>::max(),
                                                  SharedBoundsStrategy {},
                                                  SharedMemoryOptions {},
                                                  allocator);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error() == Refusal::HostMemory);
    }

    SECTION("a guard-page reservation the cap cannot hold is refused")
    {
        auto refused = SharedLinearMemory::create(
            sharedType(0, 1),
            std::numeric_limits<uint64_t>::max(),
            SharedBoundsStrategy { .check = BoundsCheck::GuardPages, .guardBytes = PageBytes },
            SharedMemoryOptions {},
            allocator);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error() == Refusal::HostMemory);
    }
}

TEST_CASE("SharedLinearMemory.guardModeReservesTheIndexRange")
{
    // Guard mode reserves the memory32 index range and the guard, whatever the maximum, so that executors can
    // elide the index check; explicit mode reserves the maximum and the tail.
    auto allocator = RecordingSharedMemoryAllocator {};
    auto const guard = SharedBoundsStrategy { .check = BoundsCheck::GuardPages, .guardBytes = 2 * PageBytes };
    auto guarded = SharedLinearMemory::create(
        sharedType(1, 3), std::numeric_limits<uint64_t>::max(), guard, SharedMemoryOptions {}, allocator);
    REQUIRE(guarded.has_value());
    REQUIRE(allocator.reservations().size() == 1);
    CHECK(allocator.reservations()[0] == Memory32IndexBytes + (2 * PageBytes));
    CHECK((*guarded)->reservedBytes() >= Memory32IndexBytes + (2 * PageBytes));
    CHECK((*guarded)->boundsStrategy() == guard);

    auto explicitly = SharedLinearMemory::create(sharedType(1, 3),
                                                 std::numeric_limits<uint64_t>::max(),
                                                 SharedBoundsStrategy {},
                                                 SharedMemoryOptions {},
                                                 allocator);
    REQUIRE(explicitly.has_value());
    REQUIRE(allocator.reservations().size() == 2);
    CHECK(allocator.reservations()[1] == 3 * PageBytes);

    // A memory of no pages keeps the tail a speculative access at its base reads.
    REQUIRE(SharedLinearMemory::create(sharedType(0, 0),
                                       std::numeric_limits<uint64_t>::max(),
                                       SharedBoundsStrategy {},
                                       SharedMemoryOptions {},
                                       allocator)
                .has_value());
    CHECK(allocator.reservations()[2] == isoline::runtime::MaxAccessWidth);

    // Which strategy a store picks: guard pages where its layout asks for a guard or a reach, covering both.
    using isoline::runtime::MemoryRequirements;
    CHECK(sharedBoundsStrategyFor(MemoryRequirements { .guardBytes = 2 * PageBytes, .reachBytes = 0 })
          == guard);
    CHECK(sharedBoundsStrategyFor(MemoryRequirements {}) == SharedBoundsStrategy {});
    CHECK(sharedBoundsStrategyFor(MemoryRequirements { .guardBytes = PageBytes,
                                                       .reachBytes = Memory32IndexBytes + (2 * PageBytes) })
          == guard);
    // A reach alone, as an Elided layout asks, picks guard pages too.
    CHECK(sharedBoundsStrategyFor(
              MemoryRequirements { .guardBytes = 0, .reachBytes = Memory32IndexBytes + (2 * PageBytes) })
          == guard);
    CHECK(reservationBytes(SharedBoundsStrategy { .check = BoundsCheck::GuardPages,
                                                  .guardBytes = std::numeric_limits<uint64_t>::max() },
                           0)
          == std::numeric_limits<uint64_t>::max());
}

TEST_CASE("SharedLinearMemory.reservationFailureIsHostMemory")
{
    // A reservation the host cannot make, wider than any address space, is refused at creation as out of host
    // memory, never later: a memory64 maximum of 2^48 pages with no budget to clamp it.
    auto refused = reservedSharedMemoryAllocator().reserve(uint64_t { 1 } << 62);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == Refusal::HostMemory);
    // Past what whole host pages of a size_t can count.
    auto const past = reservedSharedMemoryAllocator().reserve(std::numeric_limits<uint64_t>::max());
    REQUIRE_FALSE(past.has_value());
    CHECK(past.error() == Refusal::HostMemory);

    auto type = sharedType(1, uint64_t { 1 } << 48);
    type.limits.addressType = AddressType::I64;
    auto allocator = RecordingSharedMemoryAllocator {};
    auto memory =
        SharedLinearMemory::create(type,
                                   std::numeric_limits<uint64_t>::max(),
                                   SharedBoundsStrategy {},
                                   SharedMemoryOptions { .maxBytes = std::numeric_limits<uint64_t>::max() },
                                   allocator);
    REQUIRE_FALSE(memory.has_value());
    CHECK(memory.error() == Refusal::HostMemory);
    REQUIRE(allocator.reservations().size() == 1);
}

TEST_CASE("SharedLinearMemory.aMisalignedReservationIsRefused")
{
    // An embedder's reservation whose base misses SharedReservationAlignment would make an aligned guest
    // atomic a misaligned host one: refused as the embedder's, before anything is committed. Off by a byte,
    // by the widest atomic's 8 and by half the alignment; at the alignment itself, accepted.
    for (auto const offset: { uint64_t { 1 }, uint64_t { 8 }, SharedReservationAlignment / 2 })
    {
        CAPTURE(offset);
        auto allocator = OffsetSharedMemoryAllocator { offset };
        auto const refused = SharedLinearMemory::create(sharedType(1, 4),
                                                        std::numeric_limits<uint64_t>::max(),
                                                        SharedBoundsStrategy {},
                                                        SharedMemoryOptions {},
                                                        allocator);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error() == Refusal::Embedder);
    }
    auto aligned = OffsetSharedMemoryAllocator { SharedReservationAlignment };
    auto const memory = makeShared(sharedType(1, 4), aligned);
    CHECK(reinterpret_cast<uintptr_t>(memory->base()) % SharedReservationAlignment == 0);
    CHECK(zeroed(*memory, 0, PageBytes));
}

TEST_CASE("SharedLinearMemory.minimumPastTheTypeReachIsTypeMaximum")
{
    auto type = sharedType(65'537, 65'537);
    auto refused = SharedLinearMemory::create(type,
                                              std::numeric_limits<uint64_t>::max(),
                                              SharedBoundsStrategy {},
                                              SharedMemoryOptions {},
                                              reservedSharedMemoryAllocator());
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == Refusal::TypeMaximum);
}

TEST_CASE("SharedMemoryLimitTable.rowsReadTheirOptions")
{
    // Each row reads its own option: options of distinct values tell a row reading another's apart.
    auto const options = SharedMemoryOptions { .maxBytes = 0x1234'5678'9ABC, .maxWaiters = 77 };
    auto const expected = std::array<uint64_t, SharedMemoryLimitTable.size()> { 77, 0x1234'5678'9ABC };
    auto names = std::set<std::string_view> {};
    auto fields = std::set<std::string_view> {};
    for (auto const& row: SharedMemoryLimitTable)
    {
        auto const index = static_cast<std::size_t>(row.limit);
        INFO(row.name);
        CHECK(limitValue(options, row.limit) == expected[index]);
        CHECK(row.value(SharedMemoryOptions {}) == limitValue(SharedMemoryOptions {}, row.limit));
        names.insert(row.name);
        fields.insert(row.field);
    }
    CHECK(names.size() == SharedMemoryLimitTable.size());
    CHECK(fields.size() == SharedMemoryLimitTable.size());
    CHECK(limitValue(SharedMemoryOptions {}, SharedMemoryLimit::Waiters) == 65'536);
    CHECK(limitValue(SharedMemoryOptions {}, SharedMemoryLimit::Bytes) == uint64_t { 1 } << 32);
}

TEST_CASE("SharedLinearMemory.commitRefusalIsReported")
{
    // The reservation's refusal to commit, at creation or at a grow, is the refusal reported, and a refused
    // grow leaves the length as it was.
    auto allocator = CommitCappedSharedMemoryAllocator { PageBytes };
    auto memory = makeShared(sharedType(1, 4), allocator);
    auto const refused = memory->grow(1);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == Refusal::Embedder);
    CHECK(memory->sizeBytes() == PageBytes);

    auto const atCreation = SharedLinearMemory::create(sharedType(2, 4),
                                                       std::numeric_limits<uint64_t>::max(),
                                                       SharedBoundsStrategy {},
                                                       SharedMemoryOptions {},
                                                       allocator);
    REQUIRE_FALSE(atCreation.has_value());
    CHECK(atCreation.error() == Refusal::Embedder);
}
