// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <tuple>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/garbagecollection/HeapMemory.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::garbagecollection::AllocationFailure;
using isoline::garbagecollection::arrayBytes;
using isoline::garbagecollection::describe;
using isoline::garbagecollection::HalfBit;
using isoline::garbagecollection::HalfCapacityBytes;
using isoline::garbagecollection::Heap;
using isoline::garbagecollection::HeapHalf;
using isoline::garbagecollection::HeapOffset;
using isoline::garbagecollection::HeapPhase;
using isoline::garbagecollection::HeapRefusal;
using isoline::garbagecollection::HeapRefusalTable;
using isoline::garbagecollection::HostHeapMemory;
using isoline::garbagecollection::IHeapMemory;
using isoline::garbagecollection::layoutOf;
using isoline::garbagecollection::MaxHeapBytes;
using isoline::garbagecollection::MinimumHalfBytes;

namespace
{

constexpr uint64_t KiB = 1'024;

/// Heap memory from the host that records what it holds, refuses a reservation once it holds
/// refuseAbove bytes or more, remembers the most it held at once, and counts its calls and those of size 0.
class RecordingHeapMemory final: public IHeapMemory
{
  public:
    explicit RecordingHeapMemory(uint64_t refuseAbove = std::numeric_limits<uint64_t>::max()):
        _refuseAbove { refuseAbove }
    {
    }

    [[nodiscard]] std::expected<std::span<std::byte>, AllocationFailure> reserve(uint64_t bytes) override
    {
        if (bytes == 0)
            ++_emptyCalls;
        if (_held + bytes > _refuseAbove)
            return std::unexpected { AllocationFailure { .reason = HeapRefusal::Embedder } };
        auto region = _host.reserve(bytes);
        if (region)
        {
            _held += bytes;
            _peak = std::max(_peak, _held);
            ++_reservations;
        }
        return region;
    }

    void release(std::span<std::byte> region) noexcept override
    {
        if (region.empty())
            ++_emptyCalls;
        ++_releases;
        _held -= region.size();
        _host.release(region);
    }

    [[nodiscard]] uint64_t held() const noexcept { return _held; }
    [[nodiscard]] uint64_t peak() const noexcept { return _peak; }
    [[nodiscard]] std::size_t reservations() const noexcept { return _reservations; }
    [[nodiscard]] std::size_t releases() const noexcept { return _releases; }
    [[nodiscard]] std::size_t emptyCalls() const noexcept { return _emptyCalls; }

  private:
    HostHeapMemory _host;
    uint64_t _refuseAbove;
    uint64_t _held = 0;
    uint64_t _peak = 0;
    std::size_t _reservations = 0;
    std::size_t _releases = 0;
    std::size_t _emptyCalls = 0;
};

/// Heap memory that hands out a region one granule smaller than asked: an embedder breaking its contract.
class ShortHeapMemory final: public IHeapMemory
{
  public:
    [[nodiscard]] std::expected<std::span<std::byte>, AllocationFailure> reserve(uint64_t bytes) override
    {
        return _host.reserve(bytes).transform([](std::span<std::byte> region) { return region.first(8); });
    }

    void release(std::span<std::byte> region) noexcept override { _host.release(region); }

  private:
    HostHeapMemory _host;
};

/// Heap memory that hands out a region of the size asked, one byte past an 8-aligned address: an embedder
/// breaking its contract.
class MisalignedHeapMemory final: public IHeapMemory
{
  public:
    [[nodiscard]] std::expected<std::span<std::byte>, AllocationFailure> reserve(uint64_t bytes) override
    {
        return _host.reserve(bytes + 8).transform([bytes](std::span<std::byte> region) {
            return region.subspan(1, static_cast<std::size_t>(bytes));
        });
    }

    void release(std::span<std::byte> region) noexcept override
    {
        _host.release(std::span(region.data() - 1, region.size() + 8));
    }

  private:
    HostHeapMemory _host;
};

/// Bumps @p count objects of 16 bytes.
std::vector<HeapOffset> bumpObjects(Heap& heap, std::size_t count)
{
    auto offsets = std::vector<HeapOffset> {};
    for ([[maybe_unused]] auto const object: std::views::iota(std::size_t { 0 }, count))
    {
        auto const offset = heap.tryBump(16);
        REQUIRE(offset.has_value());
        offsets.push_back(*offset);
    }
    return offsets;
}

} // namespace

TEST_CASE("Heap.offsetZeroNeverAllocated")
{
    auto memory = RecordingHeapMemory {};
    auto heap = Heap { memory, 4 * MinimumHalfBytes };
    CHECK(heap.bound() == 0);
    CHECK_FALSE(heap.tryBump(8).has_value()); // an empty heap has no room: the slow path grows it
    REQUIRE(heap.grow(8).has_value());
    CHECK(heap.activeHalfStart() == 8);
    CHECK(heap.tryBump(8) == HeapOffset { 8 });
    // Every offset of a full half A, and of a full half B, names an object: none is 0 or 2^31.
    auto offsets = std::vector<HeapOffset> { 8 };
    while (auto const offset = heap.tryBump(8))
        offsets.push_back(*offset);
    CHECK(heap.usedBytes() == heap.bound());
    REQUIRE(heap.beginCollection(heap.bound()).has_value());
    CHECK(heap.activeHalfStart() == HalfBit + 8);
    while (auto const offset = heap.tryBump(8))
        offsets.push_back(*offset);
    CHECK(offsets.size() == 2 * MinimumHalfBytes / 8);
    CHECK(std::ranges::none_of(offsets, [](HeapOffset offset) { return offset == 0 || offset == HalfBit; }));
    heap.finishCollection();
}

TEST_CASE("Heap.gapHoldsNoObject")
{
    auto memory = HostHeapMemory {};
    auto heap = Heap { memory, 4 * MinimumHalfBytes };
    REQUIRE(heap.grow(8).has_value());
    REQUIRE(heap.beginCollection(heap.bound()).has_value());
    heap.leaveGap(64);
    // The gap counts in no used bytes, and the first object lands past it.
    CHECK(heap.gapBytes() == 64);
    CHECK(heap.usedBytes() == 0);
    CHECK(heap.bumpOffset() == heap.activeHalfStart() + 64);
    CHECK(heap.tryBump(16) == HeapOffset { heap.activeHalfStart() + 64 });
    CHECK(heap.usedBytes() == 16);
    heap.finishCollection();
    CHECK(heap.gapBytes() == 64);
    // The next collection's to-space has none.
    REQUIRE(heap.beginCollection(heap.bound()).has_value());
    CHECK(heap.gapBytes() == 0);
    CHECK(heap.bumpOffset() == heap.activeHalfStart());
    heap.finishCollection();
}

TEST_CASE("Heap.growsToExactlyItsHalfLimit")
{
    // A growth whose need is exactly half of maxBytes is granted, and the half is then at its limit.
    auto memory = RecordingHeapMemory {};
    auto heap = Heap { memory, 256 * KiB };
    REQUIRE(heap.grow(8).has_value());
    std::ignore = bumpObjects(heap, 1);
    REQUIRE(heap.grow(heap.halfLimit() - heap.usedBytes()).has_value());
    CHECK(heap.bound() == heap.halfLimit());
    CHECK(heap.usedBytes() == 16);
}

TEST_CASE("Heap.gapMayFillToSpace")
{
    // A gap as large as to-space leaves it no room for an object.
    auto memory = HostHeapMemory {};
    auto heap = Heap { memory, 4 * MinimumHalfBytes };
    REQUIRE(heap.grow(8).has_value());
    REQUIRE(heap.beginCollection(heap.bound()).has_value());
    heap.leaveGap(heap.bound());
    CHECK(heap.gapBytes() == heap.bound());
    CHECK(heap.usedBytes() == 0);
    CHECK_FALSE(heap.tryBump(16).has_value());
    heap.finishCollection();
}

TEST_CASE("Heap.refusesPastMaxBytes")
{
    auto memory = RecordingHeapMemory {};
    auto heap = Heap { memory, 256 * KiB };
    CHECK(heap.maxBytes() == 256 * KiB);
    CHECK(heap.halfLimit() == 128 * KiB);
    REQUIRE(heap.grow(8).has_value());
    CHECK(heap.bound() == MinimumHalfBytes);
    REQUIRE(heap.grow(MinimumHalfBytes + 8).has_value()); // doubles, and keeps what is used
    CHECK(heap.bound() == 128 * KiB);
    // The active half holds at most half of the limit: past it, growing is refused, the heap unchanged.
    CHECK(heap.grow((128 * KiB) + 8)
          == std::unexpected { AllocationFailure { .reason = HeapRefusal::Limit } });
    CHECK(heap.bound() == 128 * KiB);
    auto filled = uint64_t { 0 };
    while (heap.tryBump(64).has_value())
        filled += 64;
    CHECK(filled == 128 * KiB);
    CHECK(heap.grow(8) == std::unexpected { AllocationFailure { .reason = HeapRefusal::Limit } });
    // To-space as large as from-space fits; one granule more does not.
    CHECK(heap.beginCollection((128 * KiB) + 1)
          == std::unexpected { AllocationFailure { .reason = HeapRefusal::Limit } });
    CHECK(heap.phase() == HeapPhase::Allocating);
    REQUIRE(heap.beginCollection(128 * KiB).has_value());
    CHECK(heap.reservedBytes() == heap.maxBytes());
    heap.finishCollection();
    CHECK(memory.peak() <= 256 * KiB);
    // A limit below the minimum region gives the half all of its share at once.
    auto small = Heap { memory, 100 * KiB };
    REQUIRE(small.grow(8).has_value());
    CHECK(small.bound() == 50 * KiB);
}

TEST_CASE("Heap.hugeArrayByteSizeRefusedWithoutWrap")
{
    // 2^32 - 1 v128 elements: (2^32 - 1) x 16 = 2^36 - 16 bytes of elements, 2^36 with the header. In u32 the
    // size would wrap to 0 and the bump succeed; in u64 it is refused.
    auto const layout = layoutOf(isoline::binary::ArrayType {
        .element = isoline::binary::FieldType { .storage = { .value = isoline::binary::V128 } } });
    auto const length = std::numeric_limits<uint32_t>::max();
    CHECK(arrayBytes(layout, length) - layout.fixedBytes == (uint64_t { 1 } << 36) - 16);
    CHECK(arrayBytes(layout, length) == uint64_t { 1 } << 36);
    auto memory = RecordingHeapMemory {};
    auto heap = Heap { memory, MaxHeapBytes };
    REQUIRE(heap.grow(8).has_value());
    CHECK_FALSE(heap.tryBump(arrayBytes(layout, length)).has_value());
    CHECK(heap.grow(arrayBytes(layout, length))
          == std::unexpected { AllocationFailure { .reason = HeapRefusal::Limit } });
    CHECK(heap.usedBytes() == 0);
    CHECK(heap.tryBump(8) == HeapOffset { 8 });
    // The largest heap's half holds 2^31 - 8 bytes, so the granule used and a whole half do not fit.
    CHECK(heap.halfLimit() == HalfCapacityBytes);
    CHECK(heap.grow(HalfCapacityBytes)
          == std::unexpected { AllocationFailure { .reason = HeapRefusal::Limit } });
}

TEST_CASE("Heap.halvesAreDistinguishable")
{
    auto memory = RecordingHeapMemory {};
    auto heap = Heap { memory, 4 * MinimumHalfBytes };
    REQUIRE(heap.grow(8).has_value());
    auto const inA = bumpObjects(heap, 4);
    CHECK(heap.activeHalf() == HeapHalf::A);
    CHECK(std::ranges::all_of(inA, [&](HeapOffset offset) { return heap.isInToSpace(offset); }));
    REQUIRE(heap.beginCollection(MinimumHalfBytes).has_value());
    CHECK(heap.activeHalf() == HeapHalf::B);
    auto const inB = bumpObjects(heap, 4);
    // B is to-space: every A offset is from-space, every B offset to-space.
    CHECK(std::ranges::none_of(inA, [&](HeapOffset offset) { return heap.isInToSpace(offset); }));
    CHECK(std::ranges::all_of(inB, [&](HeapOffset offset) { return heap.isInToSpace(offset); }));
    // Both halves stay readable while collecting: an object's bytes are where its offset says.
    std::memcpy(heap.at(inA[1]), "from", 4);
    std::memcpy(heap.at(inB[1]), "to..", 4);
    CHECK(std::memcmp(heap.at(inA[1]), "from", 4) == 0);
    CHECK(heap.at(inB[0]) == heap.base());
    heap.finishCollection();
    // And the reverse: with A to-space again, every B offset is from-space.
    REQUIRE(heap.beginCollection(MinimumHalfBytes).has_value());
    CHECK(heap.activeHalf() == HeapHalf::A);
    CHECK(std::ranges::none_of(inB, [&](HeapOffset offset) { return heap.isInToSpace(offset); }));
    CHECK(std::ranges::all_of(inA, [&](HeapOffset offset) { return heap.isInToSpace(offset); }));
    CHECK(std::memcmp(heap.at(inB[1]), "to..", 4) == 0);
    heap.finishCollection();
    // The extremes of each half: one bit decides.
    CHECK(heap.isInToSpace(8));
    CHECK(heap.isInToSpace(HalfBit - 8));
    CHECK_FALSE(heap.isInToSpace(HalfBit + 8));
    CHECK_FALSE(heap.isInToSpace(std::numeric_limits<HeapOffset>::max() - 7));
}

TEST_CASE("Heap.reservedBytesCountBothHalves")
{
    // D4: the limit charges both halves, so a collection's peak never exceeds it.
    auto memory = RecordingHeapMemory {};
    auto heap = Heap { memory, 2 * MinimumHalfBytes };
    CHECK(heap.reservedBytes() == 0);
    REQUIRE(heap.grow(8).has_value());
    CHECK(heap.reservedBytes() == MinimumHalfBytes);
    std::ignore = bumpObjects(heap, 3);
    REQUIRE(heap.beginCollection(MinimumHalfBytes).has_value());
    CHECK(heap.phase() == HeapPhase::Collecting);
    CHECK(heap.reservedBytes() == 2 * MinimumHalfBytes);
    CHECK(heap.reservedBytes() == memory.held());
    CHECK(heap.usedBytes() == 0);
    heap.finishCollection();
    CHECK(heap.phase() == HeapPhase::Allocating);
    CHECK(heap.reservedBytes() == MinimumHalfBytes);
    CHECK(memory.held() == MinimumHalfBytes);
    CHECK(memory.peak() == heap.maxBytes());
}

TEST_CASE("Heap.growKeepsOffsetsAndBytes")
{
    auto memory = RecordingHeapMemory {};
    auto heap = Heap { memory, 8 * MinimumHalfBytes };
    REQUIRE(heap.grow(8).has_value());
    auto const offsets = bumpObjects(heap, 5);
    std::memcpy(heap.at(offsets[4]), "kept", 4);
    REQUIRE(heap.grow(2 * MinimumHalfBytes).has_value());
    CHECK(heap.bound() == 80 + (2 * MinimumHalfBytes)); // the used bytes and what was asked, past the double
    CHECK(heap.usedBytes() == 80);
    CHECK(std::memcmp(heap.at(offsets[4]), "kept", 4) == 0);
    CHECK(heap.tryBump(16) == HeapOffset { 8 + 80 });
    CHECK(memory.held() == heap.bound()); // the old region was given back
}

TEST_CASE("Heap.memoryRefusalLeavesTheHeapUnchanged")
{
    auto memory = RecordingHeapMemory { MinimumHalfBytes };
    auto heap = Heap { memory, 4 * MinimumHalfBytes };
    REQUIRE(heap.grow(8).has_value());
    auto const offsets = bumpObjects(heap, 2);
    auto* const base = heap.base();
    CHECK(heap.grow(MinimumHalfBytes)
          == std::unexpected { AllocationFailure { .reason = HeapRefusal::Embedder } });
    CHECK(heap.base() == base);
    CHECK(heap.beginCollection(MinimumHalfBytes)
          == std::unexpected { AllocationFailure { .reason = HeapRefusal::Embedder } });
    CHECK(heap.phase() == HeapPhase::Allocating);
    CHECK(heap.activeHalf() == HeapHalf::A);
    CHECK(heap.usedBytes() == 32);
    CHECK(heap.isInToSpace(offsets[1]));
}

TEST_CASE("Heap.emptyCollectionReservesNothing")
{
    // A collection with nothing to copy (as a stress collection at the first allocation is) keeps an empty
    // to-space: the memory is never asked for, nor given back, a region of no bytes.
    auto memory = RecordingHeapMemory {};
    {
        auto heap = Heap { memory, 4 * MinimumHalfBytes };
        REQUIRE(heap.beginCollection(0).has_value());
        CHECK(heap.phase() == HeapPhase::Collecting);
        CHECK(heap.reservedBytes() == 0);
        heap.finishCollection();
        CHECK(heap.phase() == HeapPhase::Allocating);
        REQUIRE(heap.grow(8).has_value());
        CHECK(heap.tryBump(16).has_value());
        REQUIRE(heap.beginCollection(0).has_value());
        heap.finishCollection();
        CHECK(heap.reservedBytes() == 0);
    }
    CHECK(memory.emptyCalls() == 0);
    CHECK(memory.reservations() == 1);
    CHECK(memory.releases() == memory.reservations());
    CHECK(memory.held() == 0);
}

TEST_CASE("Heap.windowFollowsTheActiveHalf")
{
    // The window an engine reads objects through is kept, not computed per read: it is the active half's
    // base, start and bound after every change of either (a growth, a collection's flip), and a refused
    // growth or collection leaves it as it was.
    auto memory = RecordingHeapMemory { 3 * MinimumHalfBytes };
    auto heap = Heap { memory, 8 * MinimumHalfBytes };
    auto const isActive = [&] {
        auto const window = heap.window();
        return window.base == heap.base() && window.start == heap.activeHalfStart()
               && window.bound == heap.bound();
    };
    CHECK(isActive());
    CHECK(heap.window().bound == 0);
    REQUIRE(heap.grow(8).has_value());
    CHECK(isActive());
    REQUIRE(heap.grow(2 * MinimumHalfBytes).has_value());
    CHECK(isActive());
    auto const before = heap.window();
    CHECK_FALSE(heap.grow(4 * MinimumHalfBytes).has_value());
    CHECK(heap.window().base == before.base);
    CHECK(isActive());
    REQUIRE(heap.beginCollection(MinimumHalfBytes).has_value());
    CHECK(heap.activeHalf() == HeapHalf::B);
    CHECK(isActive());
    heap.finishCollection();
    CHECK(isActive());
    CHECK_FALSE(heap.beginCollection(3 * MinimumHalfBytes).has_value());
    CHECK(isActive());
}

TEST_CASE("HeapMemory.hostRefusesWhatItCannotAddress")
{
    auto memory = HostHeapMemory {};
    CHECK(memory.reserve(std::numeric_limits<uint64_t>::max())
          == std::unexpected { AllocationFailure { .reason = HeapRefusal::HostMemory } });
    auto const region = memory.reserve(64);
    REQUIRE(region.has_value());
    CHECK(region->size() == 64);
    CHECK(reinterpret_cast<uintptr_t>(region->data()) % 8 == 0);
    memory.release(*region);
}

TEST_CASE("HeapMemory.everyRefusalReads")
{
    for (auto const& row: HeapRefusalTable)
        CHECK(describe(row.refusal) == row.text);
    CHECK(describe(HeapRefusal::Limit) == "above the GC heap's limit");
}

TEST_CASE("Contract.Heap.maxBytesWithinTheOffsetRange", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto memory = HostHeapMemory {};
    std::ignore = Heap { memory, MaxHeapBytes + 8 };
    FAIL("SURVIVED: a heap larger than its offsets reach");
}

TEST_CASE("Contract.Heap.bumpWholeObjects", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto memory = HostHeapMemory {};
    auto heap = Heap { memory, MinimumHalfBytes };
    REQUIRE(heap.grow(8).has_value());
    std::ignore = heap.tryBump(12);
    FAIL("SURVIVED: a bump of a size no object has");
}

TEST_CASE("Contract.Heap.fromSpaceOnlyInACollection", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto memory = HostHeapMemory {};
    auto heap = Heap { memory, MinimumHalfBytes };
    std::ignore = heap.fromSpace();
    FAIL("SURVIVED: from-space between collections");
}

TEST_CASE("Contract.Heap.growOnlyBetweenCollections", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto memory = HostHeapMemory {};
    auto heap = Heap { memory, 4 * MinimumHalfBytes };
    REQUIRE(heap.beginCollection(MinimumHalfBytes).has_value());
    std::ignore = heap.grow(8);
    FAIL("SURVIVED: to-space grown in the middle of a collection");
}

TEST_CASE("Contract.Heap.oneCollectionAtATime", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto memory = HostHeapMemory {};
    auto heap = Heap { memory, 4 * MinimumHalfBytes };
    REQUIRE(heap.beginCollection(MinimumHalfBytes).has_value());
    std::ignore = heap.beginCollection(MinimumHalfBytes);
    FAIL("SURVIVED: a collection begun inside another");
}

TEST_CASE("Contract.Heap.finishOnlyACollection", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto memory = HostHeapMemory {};
    auto heap = Heap { memory, 4 * MinimumHalfBytes };
    heap.finishCollection();
    FAIL("SURVIVED: a collection finished that never began");
}

TEST_CASE("Contract.Heap.offsetInItsRegion", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto memory = HostHeapMemory {};
    auto heap = Heap { memory, 4 * MinimumHalfBytes };
    REQUIRE(heap.grow(8).has_value());
    std::ignore = heap.at(HalfBit + 8);
    FAIL("SURVIVED: the byte of an offset in a half with no region");
}

TEST_CASE("Contract.Heap.regionOfTheSizeAsked", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto memory = ShortHeapMemory {};
    auto heap = Heap { memory, 4 * MinimumHalfBytes };
    std::ignore = heap.grow(8);
    FAIL("SURVIVED: a region smaller than the heap asked for");
}

TEST_CASE("Contract.Heap.regionAligned", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto memory = MisalignedHeapMemory {};
    auto heap = Heap { memory, 4 * MinimumHalfBytes };
    std::ignore = heap.grow(8);
    FAIL("SURVIVED: a region off the alignment the heap's objects need");
}

TEST_CASE("Contract.Heap.gapFirstInToSpace", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto memory = HostHeapMemory {};
    auto heap = Heap { memory, 4 * MinimumHalfBytes };
    REQUIRE(heap.beginCollection(MinimumHalfBytes).has_value());
    std::ignore = heap.tryBump(16);
    heap.leaveGap(64);
    FAIL("SURVIVED: a gap left behind an object");
}
