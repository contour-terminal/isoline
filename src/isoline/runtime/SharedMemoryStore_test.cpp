// SPDX-License-Identifier: Apache-2.0
//
// Shared memories in the store (plan D4, D5): defined and charged once at their effective maximum, imported
// by other stores for no bytes, grown from any of them, outliving their creator; and what a host and a data
// segment reach of them.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <future>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Segment.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/SharedMemoryAllocators.hpp>

using isoline::binary::AddressType;
using isoline::binary::ExternKind;
using isoline::binary::MemoryType;
using isoline::binary::Sharing;
using isoline::runtime::AllocationError;
using isoline::runtime::AllocationFailure;
using isoline::runtime::HeapMemoryAllocator;
using isoline::runtime::HostContext;
using isoline::runtime::Limit;
using isoline::runtime::LimitExceeded;
using isoline::runtime::MaximumClamp;
using isoline::runtime::MemAddr;
using isoline::runtime::ModuleInstance;
using isoline::runtime::Refusal;
using isoline::runtime::Store;
using isoline::runtime::StoreLimits;
using isoline::runtime::StoreServices;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::testing::RecordingSharedMemoryAllocator;

namespace
{
/// A guard-page layout of the memory32 index range and @p guardBytes of guard: what a store that elides
/// its checks lays its memories out as.
[[nodiscard]] isoline::runtime::MemoryLayout guardLayout(uint64_t guardBytes)
{
    return isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 32,
                                            .guardBytes = guardBytes };
}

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

/// Limits whose memory budget is @p pages pages.
StoreLimits memoryBudget(uint64_t pages)
{
    auto limits = StoreLimits {};
    limits.maxMemoryBytes = pages * PageBytes;
    return limits;
}

/// The address @p added holds; fails the test when it holds an error.
MemAddr addressOf(std::expected<MemAddr, AllocationError> const& added)
{
    REQUIRE(added.has_value());
    return *added;
}

/// An executor that runs nothing: a host context needs one, and these hosts invoke nothing.
class NoExecutor final: public isoline::runtime::ICodeExecutor
{
  public:
    [[nodiscard]] isoline::runtime::ExecutionEngine engine() const noexcept override
    {
        return isoline::runtime::ExecutionEngine::Reference;
    }

    [[nodiscard]] std::expected<void, isoline::runtime::Abrupt> invoke(
        Store& /*store*/,
        isoline::runtime::FuncAddr /*function*/,
        std::span<isoline::runtime::Value const> const& /*args*/,
        std::span<isoline::runtime::Value> const& /*results*/) override
    {
        return {};
    }
};

/// A polled granule that never ends the copy.
std::expected<void, Trap> noPoll() noexcept
{
    return {};
}

} // namespace

TEST_CASE("Store.sharedMemoryChargedAtMaximumOnce")
{
    // Charged its effective maximum when defined, and nothing for its grows (D4); the store's generation, a
    // cache key of its own memories, stays as it was.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { memoryBudget(64), StoreServices { .allocator = allocator } };
    auto const address = addressOf(store.addMemory(sharedType(1, 8)));
    CHECK(store.used(Limit::MemoryBytes) == 8 * PageBytes);
    CHECK(store.used(Limit::Memories) == 1);
    CHECK_FALSE(store.growthRecord().sharedMaximum().has_value());
    auto const generation = store.memoryGeneration();

    auto const grown = store.growMemory(address, 3);
    REQUIRE(grown.has_value());
    CHECK(*grown == 1);
    CHECK(store.memory(address).sizeBytes() == 4 * PageBytes);
    CHECK(store.used(Limit::MemoryBytes) == 8 * PageBytes);
    CHECK(store.memoryGeneration() == generation);

    // An unshared memory beside it is charged against what is left: 56 pages.
    CHECK(store.addMemory(MemoryType { .limits = { .min = 56, .max = std::nullopt } }).has_value());
    auto const over = store.addMemory(MemoryType { .limits = { .min = 1, .max = std::nullopt } });
    REQUIRE_FALSE(over.has_value());
    CHECK(std::get<LimitExceeded>(over.error()).limit == Limit::MemoryBytes);

    // A budget below a shared memory's minimum refuses it as the store's limit.
    auto small = Store { memoryBudget(1), StoreServices { .allocator = allocator } };
    auto const refused = small.addMemory(sharedType(2, 4));
    REQUIRE_FALSE(refused.has_value());
    CHECK(std::get<LimitExceeded>(refused.error()).limit == Limit::MemoryBytes);
    CHECK(small.used(Limit::Memories) == 0);

    // Released with an instantiation that failed, its charge comes back whole.
    store.releaseTrailing(static_cast<isoline::runtime::TableAddr>(store.tableCount()), address);
    CHECK(store.used(Limit::MemoryBytes) == 0);
}

TEST_CASE("Store.firstSharedMaximumClampIsKept")
{
    // The growth record notes the first clamp of a shared maximum: a second memory clamped otherwise does not
    // overwrite it. Ten reservable pages hold nine beside the tail; the first memory is clamped there (nine
    // pages charged of sixteen), the second by the seven left.
    auto allocator = HeapMemoryAllocator {};
    auto shared = RecordingSharedMemoryAllocator { 10 * PageBytes };
    auto store =
        Store { memoryBudget(16), StoreServices { .allocator = allocator, .sharedAllocator = &shared } };
    auto const first = addressOf(store.addMemory(sharedType(1, 100)));
    CHECK(store.memory(first).shared()->maximumClamp() == MaximumClamp::Reservable);
    CHECK(store.growthRecord().sharedMaximum() == MaximumClamp::Reservable);

    auto const second = addressOf(store.addMemory(sharedType(1, 100)));
    CHECK(store.memory(second).shared()->maximumClamp() == MaximumClamp::Budget);
    CHECK(store.memory(second).shared()->effectiveMaximumPages() == 7);
    CHECK(store.growthRecord().sharedMaximum() == MaximumClamp::Reservable);
}

TEST_CASE("Store.sharedMemoryPastFourGiBUnderALargerBudget")
{
    // A store's own shared memory is capped by what is left of its budget alone (D4), not by
    // SharedMemoryOptions::maxBytes, which caps an embedder-created one: a memory64 maximum of 8 GiB under a
    // 16 GiB budget keeps its maximum. It reserves the 8 GiB and commits its one page.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { memoryBudget(uint64_t { 1 } << 18), StoreServices { .allocator = allocator } };
    auto type = sharedType(1, uint64_t { 1 } << 17);
    type.limits.addressType = AddressType::I64;
    auto const address = addressOf(store.addMemory(type));
    auto const& memory = *store.memory(address).shared();
    CHECK(memory.effectiveMaximumPages() == uint64_t { 1 } << 17);
    CHECK(memory.maximumClamp() == MaximumClamp::None);
    CHECK(memory.reservedBytes() >= uint64_t { 1 } << 33);
    CHECK_FALSE(store.growthRecord().sharedMaximum().has_value());
    CHECK(store.used(Limit::MemoryBytes) == uint64_t { 1 } << 33);
    CHECK(memory.options().maxBytes < uint64_t { 1 } << 33);
}

TEST_CASE("Store.importingStoreChargesNoBytes")
{
    auto allocator = HeapMemoryAllocator {};
    auto creator = Store { memoryBudget(64), StoreServices { .allocator = allocator } };
    auto const defined = addressOf(creator.addMemory(sharedType(1, 8)));
    auto importer = Store { memoryBudget(1), StoreServices { .allocator = allocator } };
    auto const imported = addressOf(importer.importSharedMemory(creator.memory(defined).shared()));
    CHECK(importer.used(Limit::MemoryBytes) == 0);
    CHECK(importer.used(Limit::Memories) == 1);
    CHECK(importer.memory(imported).shared() == creator.memory(defined).shared());
    CHECK(importer.memory(imported).type == sharedType(1, 8));

    // A grow in either store is the other's too: one memory, not a copy.
    REQUIRE(importer.growMemory(imported, 2).has_value());
    CHECK(creator.memory(defined).sizeBytes() == 3 * PageBytes);

    SECTION("it still counts as one of its memories")
    {
        auto limits = StoreLimits {};
        limits.maxMemories = 0;
        auto full = Store { limits, StoreServices { .allocator = allocator } };
        auto const refused = full.importSharedMemory(creator.memory(defined).shared());
        REQUIRE_FALSE(refused.has_value());
        CHECK(std::get<LimitExceeded>(refused.error()).limit == Limit::Memories);
    }
}

TEST_CASE("Store.growRefusalReportedInGrowingStore")
{
    auto allocator = HeapMemoryAllocator {};
    auto creator = Store { memoryBudget(64), StoreServices { .allocator = allocator } };
    auto const defined = addressOf(creator.addMemory(sharedType(1, 2)));
    auto importer = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const imported = addressOf(importer.importSharedMemory(creator.memory(defined).shared()));
    auto const refused = importer.growMemory(imported, 5);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == Refusal::TypeMaximum);
    CHECK(importer.growthRecord().memory() == Refusal::TypeMaximum);
    CHECK_FALSE(creator.growthRecord().memory().has_value());
}

TEST_CASE("Store.sharedMemoryOutlivesItsCreator")
{
    auto allocator = HeapMemoryAllocator {};
    auto creator = std::make_unique<Store>(memoryBudget(64), StoreServices { .allocator = allocator });
    auto const defined = addressOf(creator->addMemory(sharedType(1, 4)));
    auto const marker = std::array { std::byte { 1 }, std::byte { 2 }, std::byte { 3 } };
    creator->memory(defined).shared()->write(100, marker);
    auto importer = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const imported = addressOf(importer.importSharedMemory(creator->memory(defined).shared()));
    creator.reset();

    auto const& memory = importer.memory(imported);
    auto read = std::array<std::byte, 3> {};
    memory.shared()->read(100, read);
    CHECK(read == marker);
    REQUIRE(importer.growMemory(imported, 3).has_value());
    CHECK(memory.sizeBytes() == 4 * PageBytes);
    CHECK(memory.shared().use_count() == 1);
}

TEST_CASE("Store.guardShortfallRefusedOnImport")
{
    // A store whose executors elide the index check (guard pages) cannot import a memory reserved for
    // explicit checks only: its reservation does not cover the memory32 index range and the guard.
    auto allocator = HeapMemoryAllocator {};
    auto explicitly = Store { memoryBudget(64), StoreServices { .allocator = allocator } };
    auto const defined = addressOf(explicitly.addMemory(sharedType(1, 4)));
    auto guarded =
        Store { StoreLimits {},
                StoreServices { .allocator = allocator, .guardPageLayout = guardLayout(PageBytes) } };
    auto const refused = guarded.importSharedMemory(explicitly.memory(defined).shared());
    REQUIRE_FALSE(refused.has_value());
    CHECK(std::get<AllocationFailure>(refused.error())
          == AllocationFailure { .kind = ExternKind::Memory, .reason = Refusal::Guard });
    CHECK(guarded.used(Limit::Memories) == 0);

    SECTION("a guard-page memory serves both")
    {
        auto const guardedMemory = addressOf(guarded.addMemory(sharedType(1, 4)));
        CHECK(guarded.memory(guardedMemory).shared()->reservedBytes() >= (uint64_t { 1 } << 32) + PageBytes);
        CHECK(explicitly.importSharedMemory(guarded.memory(guardedMemory).shared()).has_value());
        auto other =
            Store { StoreLimits {},
                    StoreServices { .allocator = allocator, .guardPageLayout = guardLayout(PageBytes) } };
        CHECK(other.importSharedMemory(guarded.memory(guardedMemory).shared()).has_value());
        auto wider =
            Store { StoreLimits {},
                    StoreServices { .allocator = allocator, .guardPageLayout = guardLayout(2 * PageBytes) } };
        CHECK_FALSE(wider.importSharedMemory(guarded.memory(guardedMemory).shared()).has_value());
    }
}

TEST_CASE("Store.tenThousandSharedMemories")
{
    // The hostile count: as many shared memories as the default maxMemories admits, each reserving its own
    // address space, then one more refused by the count.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    for (auto const index: std::views::iota(uint32_t { 0 }, StoreLimits {}.maxMemories))
    {
        auto const added = store.addMemory(sharedType(0, 1));
        if (!added.has_value())
            FAIL("shared memory " << index << " refused");
    }
    auto const over = store.addMemory(sharedType(0, 1));
    REQUIRE_FALSE(over.has_value());
    CHECK(std::get<LimitExceeded>(over.error()).limit == Limit::Memories);
}

TEST_CASE("Instantiate.sharedDataSegmentUsesSharedWrite", "[threading]")
{
    // The copy an active data segment, or memory.init, makes into a shared memory (copySegmentToShared(),
    // which instantiation takes for a shared memory): checked and masked as copySegment() is, and written in
    // relaxed steps, so an agent reading the bytes meanwhile is no data race (clang-tsan fails a plain copy).
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { memoryBudget(64), StoreServices { .allocator = allocator } };
    auto const& memory = store.memory(addressOf(store.addMemory(sharedType(1, 1))));
    auto const& shared = *memory.shared();
    auto segment = std::vector<std::byte>(4096);
    for (auto const index: std::views::iota(std::size_t { 0 }, segment.size()))
        segment[index] = static_cast<std::byte>(index * 7U);

    auto stop = std::atomic<bool> { false };
    auto reader = std::async(std::launch::async, [&] {
        auto sum = uint64_t {};
        while (!stop.load(std::memory_order_acquire))
            for (auto const offset: std::views::iota(uint64_t { 0 }, uint64_t { 64 }))
                sum += isoline::runtime::sharedPlainLoad<uint64_t>(shared.base() + 1000 + (offset * 8));
        return sum;
    });
    for (auto const round: std::views::iota(0, 50))
    {
        static_cast<void>(round);
        auto const copied = isoline::runtime::copySegmentToShared(std::span<std::byte const> { segment },
                                                                  0,
                                                                  segment.size(),
                                                                  shared.base(),
                                                                  shared.sizeBytes(),
                                                                  1000,
                                                                  TrapCode::OutOfBoundsMemoryAccess,
                                                                  noPoll);
        REQUIRE(copied.has_value());
    }
    stop.store(true, std::memory_order_release);
    REQUIRE(reader.wait_for(Deadline) == std::future_status::ready);
    static_cast<void>(reader.get());
    auto read = std::vector<std::byte>(segment.size());
    shared.read(1000, read);
    CHECK(read == segment);

    SECTION("out of bounds traps and writes nothing")
    {
        auto const zeros = std::vector<std::byte>(16);
        auto const refused = isoline::runtime::copySegmentToShared(std::span<std::byte const> { segment },
                                                                   0,
                                                                   16,
                                                                   shared.base(),
                                                                   shared.sizeBytes(),
                                                                   PageBytes - 8,
                                                                   TrapCode::OutOfBoundsMemoryAccess,
                                                                   noPoll);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == TrapCode::OutOfBoundsMemoryAccess);
        auto tail = std::vector<std::byte>(8);
        shared.read(PageBytes - 8, tail);
        CHECK(tail == std::vector<std::byte>(8));
    }
}

TEST_CASE("HostContext.callerMemoryRefusesShared")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { memoryBudget(64), StoreServices { .allocator = allocator } };
    auto const shared = addressOf(store.addMemory(sharedType(1, 1)));
    auto const unshared = addressOf(store.addMemory(MemoryType { .limits = { .min = 1, .max = 1 } }));
    auto instance = ModuleInstance {};
    instance.memories = { shared, unshared };
    auto const caller = store.addModuleInstance(std::move(instance));
    auto executor = NoExecutor {};
    auto context = HostContext { store, executor, caller };
    CHECK_FALSE(context.callerMemory(0).has_value());
    REQUIRE(context.callerMemory(1).has_value());
    CHECK(context.callerMemory(1)->size() == PageBytes);
    CHECK_FALSE(context.callerMemory(2).has_value());
    CHECK(context.callerSharedLinearMemory(1) == nullptr);
    CHECK(context.callerSharedLinearMemory(2) == nullptr);
    auto const callerless = HostContext { store, executor, std::nullopt };
    CHECK(callerless.callerSharedLinearMemory(0) == nullptr);
}

TEST_CASE("HostContext.callerSharedLinearMemoryReadsAndWrites")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { memoryBudget(64), StoreServices { .allocator = allocator } };
    auto const shared = addressOf(store.addMemory(sharedType(1, 2)));
    auto instance = ModuleInstance {};
    instance.memories = { shared };
    auto const caller = store.addModuleInstance(std::move(instance));
    auto executor = NoExecutor {};
    auto context = HostContext { store, executor, caller };
    auto const memory = context.callerSharedLinearMemory(0);
    REQUIRE(memory != nullptr);
    CHECK(memory == store.memory(shared).shared());
    auto const written = std::array { std::byte { 0xAB }, std::byte { 0xCD } };
    memory->write(PageBytes - 2, written);
    auto read = std::array<std::byte, 2> {};
    store.memory(shared).shared()->read(PageBytes - 2, read);
    CHECK(read == written);
    CHECK(isoline::runtime::sharedPlainLoad<uint16_t>(memory->base() + PageBytes - 2) == 0xCDAB);
}
