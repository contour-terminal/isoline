// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <ranges>
#include <set>
#include <span>
#include <tuple>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/CopyingCollector.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/garbagecollection/HeapMemory.hpp>
#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/garbagecollection/testing/HeapShapes.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueWords.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::binary::AbstractHeapType;
using isoline::garbagecollection::AllocationFailure;
using isoline::garbagecollection::ArrayHeaderBytes;
using isoline::garbagecollection::CollectionCause;
using isoline::garbagecollection::CollectionGranuleBytes;
using isoline::garbagecollection::CollectionPollItems;
using isoline::garbagecollection::CollectionStop;
using isoline::garbagecollection::FromSpace;
using isoline::garbagecollection::HalfBit;
using isoline::garbagecollection::HeapHalf;
using isoline::garbagecollection::HeapOffset;
using isoline::garbagecollection::HeapPhase;
using isoline::garbagecollection::HostHeapMemory;
using isoline::garbagecollection::ICollector;
using isoline::garbagecollection::IHeapMemory;
using isoline::garbagecollection::IRootSource;
using isoline::garbagecollection::makeCopyingCollector;
using isoline::garbagecollection::MinimumHalfBytes;
using isoline::garbagecollection::PollMode;
using isoline::garbagecollection::RootEncoding;
using isoline::garbagecollection::RootEncodingTable;
using isoline::garbagecollection::RootVisitor;
using isoline::garbagecollection::RootWalk;
using isoline::garbagecollection::testing::shapes::arrayRef;
using isoline::garbagecollection::testing::shapes::elementAt;
using isoline::garbagecollection::testing::shapes::exnRef;
using isoline::garbagecollection::testing::shapes::FirstField;
using isoline::garbagecollection::testing::shapes::i31Ref;
using isoline::garbagecollection::testing::shapes::KeepingHeapMemory;
using isoline::garbagecollection::testing::shapes::refOf;
using isoline::garbagecollection::testing::shapes::ScriptedPoll;
using isoline::garbagecollection::testing::shapes::SecondField;
using isoline::garbagecollection::testing::shapes::Shape;
using isoline::garbagecollection::testing::shapes::structRef;
using isoline::garbagecollection::testing::shapes::WideLastField;
using isoline::garbagecollection::testing::shapes::World;
using isoline::runtime::I32;
using isoline::runtime::RawValue;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::Value;

namespace
{

/// The boxes of buildShapes()'s chain: enough granules that a collection of it polls three times.
constexpr auto ChainBoxes = uint32_t { 13'000 };

/// The value of buildShapes()'s chain's last leaf.
constexpr auto ChainEnd = uint32_t { 7 };

/// Builds every shape in @p world, each root category holding some: a diamond whose bottom refers back to its
/// top, a deep chain, an array of leaves, i31s and a null, an externalized byte array, numbers, and two
/// exceptions: an escaped one and one a field refers to, whose payloads refer to objects only they keep.
void buildShapes(World& world)
{
    auto const top = world.allocate(Shape::Pair);
    auto const left = world.allocate(Shape::Box);
    auto const right = world.allocate(Shape::Box);
    auto const bottom = world.allocate(Shape::Box);
    world.setField(top, FirstField, structRef(left));
    world.setField(top, SecondField, structRef(right));
    world.setField(left, FirstField, structRef(bottom));
    world.setField(right, FirstField, structRef(bottom));
    world.setField(bottom, FirstField, structRef(top));
    std::ignore = world.leaf(99); // Garbage.

    auto const head = world.allocate(Shape::Box);
    auto link = head;
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 1 }, ChainBoxes))
    {
        auto const next = world.allocate(Shape::Box);
        world.setField(link, FirstField, structRef(next));
        link = next;
    }
    world.setField(link, FirstField, structRef(world.leaf(ChainEnd)));

    auto const array = world.allocate(Shape::RefArray, 20);
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 19 }))
        world.setField(
            array, elementAt(index), index % 2 == 0 ? structRef(world.leaf(index)) : i31Ref(index));
    auto const bytes = world.allocate(Shape::ByteArray, 100);
    std::memset(world.heap.at(bytes) + isoline::garbagecollection::ArrayHeaderBytes, 0x5A, 100);

    world.exceptions.payloads[1] = { Value { structRef(world.leaf(11)) }, Value { I32 { 3 } } };
    world.exceptions.escaped = { 1 };
    world.exceptions.payloads[2] = { Value { structRef(world.leaf(22)) } };
    world.exceptions.payloads[3] = { Value { structRef(world.leaf(33)) } }; // Unreached.
    auto const thrower = world.allocate(Shape::Box);
    world.setField(thrower, FirstField, exnRef(2));
    std::ignore = world.leaf(98); // Garbage.

    world.store.cells = { Value { structRef(top) },
                          Value { arrayRef(array) },
                          Value { i31Ref(5) },
                          Value { isoline::runtime::nullReference({ .kind = AbstractHeapType::Any }) },
                          Value { I32 { 4 } } };
    world.registrations.cells = { Value { structRef(head) } };
    world.host.cells = { Value { arrayRef(bytes, AbstractHeapType::Extern) } };
    world.pending.cells = { Value { structRef(thrower) } };
}

/// Checks that @p world holds what buildShapes() built, reached from its roots.
void checkShapes(World& world)
{
    auto const top = refOf(world.store.cells[0]).address;
    auto const left = world.field(top, FirstField).address;
    auto const right = world.field(top, SecondField).address;
    auto const bottom = world.field(left, FirstField).address;
    CHECK(world.field(right, FirstField).address == bottom);
    CHECK(world.field(bottom, FirstField) == structRef(top));

    auto link = refOf(world.registrations.cells[0]).address;
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, ChainBoxes))
        link = world.field(link, FirstField).address;
    CHECK(world.leafValue(link) == ChainEnd);

    auto const array = refOf(world.store.cells[1]).address;
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 19 }))
    {
        auto const element = world.field(array, elementAt(index));
        if (index % 2 == 0)
            CHECK(world.leafValue(element.address) == index);
        else
            CHECK(element == i31Ref(index));
    }
    CHECK(world.field(array, elementAt(19)).kind == RefKind::Null);
    auto const bytes = refOf(world.host.cells[0]);
    CHECK(bytes.heap.kind == AbstractHeapType::Extern);
    CHECK(
        std::to_integer<int>(world.heap.at(bytes.address)[isoline::garbagecollection::ArrayHeaderBytes + 99])
        == 0x5A);
    CHECK(world.leafValue(refOf(world.exceptions.payloads[1][0]).address) == 11);
    CHECK(world.leafValue(refOf(world.exceptions.payloads[2][0]).address) == 22);
    CHECK(world.exceptions.reclaimed.test(3));
    CHECK_FALSE(world.exceptions.reclaimed.test(1));
    CHECK_FALSE(world.exceptions.reclaimed.test(2));
}

/// Every root of @p world, in category order.
[[nodiscard]] std::vector<Value> rootsOf(World const& world)
{
    auto roots = std::vector<Value> {};
    for (auto const* const source: { &world.store, &world.registrations, &world.host, &world.pending })
        roots.insert(roots.end(), source->cells.begin(), source->cells.end());
    return roots;
}

/// Whether @p offset lies in half B.
[[nodiscard]] bool inHalfB(HeapOffset offset) noexcept
{
    return (offset & HalfBit) != 0;
}

/// A root source of one cell of every shape, each holding a reference to a leaf of its own.
class EveryEncodingSource final: public IRootSource
{
  public:
    [[nodiscard]] RootWalk visitRoots(RootVisitor& visitor) override
    {
        for (auto const& row: RootEncodingTable)
            if (visitor.visit(row.encoding, cellOf(row.encoding)) == RootWalk::Stop)
                return RootWalk::Stop;
        return RootWalk::Continue;
    }

    /// The cell of shape @p encoding. A switch, so that a new shape needs a cell here.
    [[nodiscard]] void* cellOf(RootEncoding encoding) noexcept
    {
        switch (encoding)
        {
            case RootEncoding::ValueCell: return &value;
            case RootEncoding::RawValueCell: return &raw;
            case RootEncoding::SlotPair: return slots.data();
            case RootEncoding::ReferenceWord: return &word;
            case RootEncoding::TwoWordReference: return twoWords.data();
            case RootEncoding::RefCell: return &ref;
            case RootEncoding::TableSlot: return tableSlot.data();
        }
        return nullptr;
    }

    Value value;
    RawValue raw {};
    std::array<uint64_t, 2> slots {};
    uint64_t word = 0;
    std::array<uint64_t, 2> twoWords {};
    Ref ref {};
    std::array<uint64_t, 2> tableSlot {}; ///< A table slot: the reference's word, then a dispatch row's.
};

/// A table of value cells reported as one span (RootVisitor::visitCells()), as a store's table is.
class TableSource final: public IRootSource
{
  public:
    [[nodiscard]] RootWalk visitRoots(RootVisitor& visitor) override
    {
        ++walks;
        return visitor.visitCells(RootEncoding::ValueCell, std::span(cells));
    }

    std::vector<Value> cells; ///< The cells.
    uint64_t walks = 0;       ///< The walks that visited it, each call of visitRoots().
};

/// Heap memory from the host whose regions come filled with one word, as reused memory holds what it last
/// held: so that a read of to-space before anything was copied there reads that word, not zeroes.
class FilledHeapMemory final: public IHeapMemory
{
  public:
    [[nodiscard]] std::expected<std::span<std::byte>, AllocationFailure> reserve(uint64_t bytes) override
    {
        auto region = _host.reserve(bytes);
        if (region)
            for (auto const word: std::views::iota(std::size_t { 0 }, region->size() / sizeof(fill)))
                std::memcpy(region->data() + (word * sizeof(fill)), &fill, sizeof(fill));
        return region;
    }

    void release(std::span<std::byte> region) noexcept override { _host.release(region); }

    uint64_t fill = 0; ///< The word every region reserved from now on is filled with.

  private:
    HostHeapMemory _host;
};

/// Resumes the collection @p collector started with @p started until it completes, or @p most slices ran: a
/// collection that does not advance from slice to slice ends the test instead of hanging it.
/// @return The slices it took, the first included.
[[nodiscard]] uint64_t resumeAtMost(ICollector& collector,
                                    isoline::garbagecollection::CollectionContext& context,
                                    std::expected<void, CollectionStop> started,
                                    uint64_t most)
{
    auto slices = uint64_t { 1 };
    while (!started && slices < most)
    {
        ++slices;
        started = collector.resumeCollection(context, PollMode::Polls);
    }
    CHECK(started.has_value());
    return slices;
}

/// Runs the collection @p collector started with @p started to its end, resuming it after every pause.
/// @return The slices it took, the first included.
[[nodiscard]] uint64_t resumeToTheEnd(ICollector& collector,
                                      isoline::garbagecollection::CollectionContext& context,
                                      std::expected<void, CollectionStop> started)
{
    auto slices = uint64_t { 1 };
    while (!started)
    {
        ++slices;
        started = collector.resumeCollection(context, PollMode::Polls);
    }
    return slices;
}

} // namespace

TEST_CASE("CopyingCollector.keepsReachableReclaimsRest")
{
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    auto const pair = world.allocate(Shape::Pair);
    std::ignore = world.leaf(7);
    auto const child = world.leaf(42);
    world.setField(pair, FirstField, structRef(child));
    world.setField(pair, SecondField, i31Ref(5));
    world.store.cells = { Value { structRef(pair) } };
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);
    auto const collector = makeCopyingCollector(FromSpace::Release);

    REQUIRE(collector->collect(CollectionCause::HeapFull, context));
    CHECK_FALSE(collector->isPaused());
    CHECK(world.heap.phase() == HeapPhase::Allocating);
    CHECK(world.heap.activeHalf() == HeapHalf::B);
    // The pair and its child moved; the unreachable leaf did not.
    CHECK(world.heap.usedBytes() == 24 + 16);
    auto const moved = refOf(world.store.cells[0]);
    CHECK(inHalfB(moved.address));
    CHECK(world.leafValue(world.field(moved.address, FirstField).address) == 42);
    CHECK(world.field(moved.address, SecondField) == i31Ref(5));
    CHECK(world.exceptions.collections == 1);
    CHECK(poll.calls == 0);

    // A second collection moves them back.
    REQUIRE(collector->collect(CollectionCause::HeapFull, context));
    CHECK(world.heap.activeHalf() == HeapHalf::A);
    CHECK(world.heap.usedBytes() == 24 + 16);
    CHECK(world.leafValue(world.field(refOf(world.store.cells[0]).address, FirstField).address) == 42);
}

TEST_CASE("CopyingCollector.updatesEveryRootEncoding")
{
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    auto source = EveryEncodingSource {};
    auto const codeWord = uint64_t { 0x0000'0010'0000'0004 };
    // Each shape holds a leaf of its own, the views alternating, so that each cell's update is seen alone.
    auto const referenceOf = [&](RootEncoding encoding) {
        auto const index = static_cast<uint32_t>(encoding);
        return structRef(world.leaf(100 + index),
                         index % 2 == 0 ? AbstractHeapType::Any : AbstractHeapType::Extern);
    };
    source.value = referenceOf(RootEncoding::ValueCell);
    source.raw = isoline::runtime::encodeValue(referenceOf(RootEncoding::RawValueCell));
    source.slots = isoline::runtime::encodeValue(referenceOf(RootEncoding::SlotPair)).words;
    source.word = isoline::runtime::referenceWord(referenceOf(RootEncoding::ReferenceWord));
    source.twoWords = { isoline::runtime::referenceWord(referenceOf(RootEncoding::TwoWordReference)),
                        codeWord };
    source.ref = referenceOf(RootEncoding::RefCell);
    auto const rowWord = uint64_t { 0x0000'0020'0000'0008 };
    source.tableSlot = { isoline::runtime::referenceWord(referenceOf(RootEncoding::TableSlot)), rowWord };
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);
    context.roots.host = source;

    REQUIRE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, context));
    CHECK(world.heap.usedBytes() == RootEncodingTable.size() * 16);
    for (auto const& row: RootEncodingTable)
    {
        auto const index = static_cast<uint32_t>(row.encoding);
        auto const reference = row.read(source.cellOf(row.encoding));
        CHECK(reference.kind == RefKind::Struct);
        CHECK(reference.heap.kind == (index % 2 == 0 ? AbstractHeapType::Any : AbstractHeapType::Extern));
        CHECK(inHalfB(reference.address));
        CHECK(world.leafValue(reference.address) == 100 + index);
    }
    // The spill's code word and the table slot's dispatch row are not references, and are never written.
    CHECK(source.twoWords[1] == codeWord);
    CHECK(source.tableSlot[1] == rowWord);
}

TEST_CASE("CopyingCollector.preservesCyclesAndSharing")
{
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    auto const top = world.allocate(Shape::Pair);
    auto const left = world.allocate(Shape::Box);
    auto const right = world.allocate(Shape::Box);
    auto const bottom = world.allocate(Shape::Box);
    world.setField(top, FirstField, structRef(left));
    world.setField(top, SecondField, structRef(right));
    world.setField(left, FirstField, structRef(bottom));
    world.setField(right, FirstField, structRef(bottom));
    world.setField(bottom, FirstField, structRef(top));
    // The same object from two roots, and roots that refer to no object.
    world.store.cells = { Value { structRef(top) },
                          Value { i31Ref(3) },
                          Value { isoline::runtime::nullReference({ .kind = AbstractHeapType::Any }) },
                          Value { structRef(bottom) } };
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);

    REQUIRE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, context));
    // Each object copied once, the roots first in their order, then breadth-first: a diamond stays a diamond,
    // the cycle a cycle. The bottom is a root too, so it is copied before the boxes the scan reaches.
    CHECK(world.heap.usedBytes() == 24 + (3 * 16));
    auto const start = world.heap.activeHalfStart();
    auto const movedBottom = start + 24;
    CHECK(refOf(world.store.cells[0]) == structRef(start));
    CHECK(refOf(world.store.cells[3]) == structRef(movedBottom));
    CHECK(world.field(start, FirstField) == structRef(start + 40));
    CHECK(world.field(start, SecondField) == structRef(start + 56));
    CHECK(world.field(start + 40, FirstField) == structRef(movedBottom));
    CHECK(world.field(start + 56, FirstField) == structRef(movedBottom));
    CHECK(world.field(movedBottom, FirstField) == structRef(start));
    CHECK(refOf(world.store.cells[1]) == i31Ref(3));
    CHECK(refOf(world.store.cells[2]).kind == RefKind::Null);
}

TEST_CASE("CopyingCollector.tracesExternalizedViews")
{
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    auto const externalized = world.leaf(1);
    auto const box = world.allocate(Shape::Box);
    auto const array = world.allocate(Shape::RefArray, 1);
    world.setField(array, elementAt(0), structRef(world.leaf(2)));
    world.setField(box, FirstField, arrayRef(array, AbstractHeapType::Extern));
    world.store.cells = { Value { structRef(externalized, AbstractHeapType::Extern) },
                          Value { structRef(box) } };
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);

    REQUIRE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, context));
    // Traced by kind, whatever the view, which the move keeps.
    auto const root = refOf(world.store.cells[0]);
    CHECK(root.heap.kind == AbstractHeapType::Extern);
    CHECK(world.leafValue(root.address) == 1);
    auto const field = world.field(refOf(world.store.cells[1]).address, FirstField);
    CHECK(field.kind == RefKind::Array);
    CHECK(field.heap.kind == AbstractHeapType::Extern);
    CHECK(world.leafValue(world.field(field.address, elementAt(0)).address) == 2);
    CHECK(world.heap.usedBytes() == 16 + 16 + 24 + 16);
}

TEST_CASE("CopyingCollector.tracesThroughExceptionPayloads")
{
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    world.exceptions.payloads[1] = { Value { structRef(world.leaf(11)) }, Value { I32 { 3 } } };
    world.exceptions.payloads[2] = { Value { structRef(world.leaf(22)) } };
    world.exceptions.payloads[3] = { Value { structRef(world.leaf(33)) } };
    world.exceptions.escaped = { 1 };
    // Exception 2 is reached through a field, and twice; exception 3 not at all.
    auto const box = world.allocate(Shape::Box);
    world.setField(box, FirstField, exnRef(2));
    world.store.cells = { Value { structRef(box) }, Value { exnRef(2) } };
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);

    REQUIRE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::ExceptionArenaFull, context));
    CHECK(world.heap.usedBytes() == uint64_t { 48 });
    CHECK(world.leafValue(refOf(world.exceptions.payloads[1][0]).address) == 11);
    CHECK(inHalfB(refOf(world.exceptions.payloads[1][0]).address));
    CHECK(world.leafValue(refOf(world.exceptions.payloads[2][0]).address) == 22);
    CHECK(world.exceptions.payloads[1][1] == Value { I32 { 3 } });
    CHECK(world.field(refOf(world.store.cells[0]).address, FirstField) == exnRef(2));
    CHECK(world.exceptions.reclaimed.test(3));
    CHECK_FALSE(world.exceptions.reclaimed.test(1));
    CHECK_FALSE(world.exceptions.reclaimed.test(2));
    CHECK(world.exceptions.collections == 1);
}

TEST_CASE("CopyingCollector.copyOrderIsDeterministic")
{
    auto firstMemory = HostHeapMemory {};
    auto first = World { firstMemory };
    auto secondMemory = HostHeapMemory {};
    auto second = World { secondMemory };
    buildShapes(first);
    buildShapes(second);
    auto poll = ScriptedPoll {};
    auto firstContext = first.context(poll);
    auto secondContext = second.context(poll);

    REQUIRE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, firstContext));
    REQUIRE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, secondContext));
    checkShapes(first);
    CHECK(first.activeBytes() == second.activeBytes());
    CHECK(rootsOf(first) == rootsOf(second));
    // Root order first: the escaped exception's payload is visited after the scan, so the store's first
    // root is the first copy.
    CHECK(refOf(first.store.cells[0]).address == first.heap.activeHalfStart());
}

TEST_CASE("CopyingCollector.growsByDoublingWithinLimit")
{
    auto memory = KeepingHeapMemory {};
    auto world = World { memory, 8 * MinimumHalfBytes };
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);
    auto const collector = makeCopyingCollector(FromSpace::Release);
    auto const liveArray = [&] {
        world.store.cells.emplace_back(arrayRef(world.allocate(Shape::ByteArray, 40'000)));
    };

    liveArray();
    CHECK(world.heap.bound() == MinimumHalfBytes);
    // 40 KiB of 64 live: more than half, so the half doubles.
    REQUIRE(collector->collect(CollectionCause::HeapFull, context));
    CHECK(world.heap.bound() == 2 * MinimumHalfBytes);
    // 40 KiB of 128 live: it stays.
    REQUIRE(collector->collect(CollectionCause::HeapFull, context));
    CHECK(world.heap.bound() == 2 * MinimumHalfBytes);
    liveArray();
    REQUIRE(collector->collect(CollectionCause::HeapFull, context));
    CHECK(world.heap.bound() == 4 * MinimumHalfBytes);
    // At half of the limit it grows no further, however full.
    liveArray();
    liveArray();
    REQUIRE(collector->collect(CollectionCause::HeapFull, context));
    CHECK(world.heap.bound() == 4 * MinimumHalfBytes);
    CHECK(world.heap.usedBytes() == uint64_t { 4 } * 40'016);
    CHECK(memory.peak <= 8 * MinimumHalfBytes);
}

TEST_CASE("CopyingCollector.pollsEveryCollectionPollItems")
{
    // CollectionPollItems boxes, each the root of a leaf of its own: units are the roots, then each box's
    // granule, then each leaf's.
    auto const boxesWithLeaves = [](World& world) {
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(CollectionPollItems)))
        {
            auto const box = world.allocate(Shape::Box);
            world.setField(box, FirstField, structRef(world.leaf(index)));
            world.store.cells.emplace_back(structRef(box));
        }
    };

    SECTION("a poll after every CollectionPollItems units, never before the first")
    {
        auto memory = HostHeapMemory {};
        auto world = World { memory };
        boxesWithLeaves(world);
        auto poll = ScriptedPoll {};
        auto context = world.context(poll);
        REQUIRE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, context));
        CHECK(poll.calls == ((3 * CollectionPollItems) - 1) / CollectionPollItems);
    }

    SECTION("the first poll comes after every root and before the first granule")
    {
        auto memory = HostHeapMemory {};
        auto world = World { memory };
        boxesWithLeaves(world);
        auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Once };
        auto context = world.context(poll);
        CHECK(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, context)
              == std::unexpected { CollectionStop::Interrupted });
        CHECK(world.heap.usedBytes() == CollectionPollItems * 16);
    }

    SECTION("the second comes after every box's granule and before the first leaf's")
    {
        auto memory = HostHeapMemory {};
        auto world = World { memory };
        boxesWithLeaves(world);
        auto poll = ScriptedPoll { 2, ScriptedPoll::Repeat::Once };
        auto context = world.context(poll);
        auto const collector = makeCopyingCollector(FromSpace::Release);
        CHECK(collector->collect(CollectionCause::HeapFull, context)
              == std::unexpected { CollectionStop::Interrupted });
        CHECK(world.heap.usedBytes() == CollectionPollItems * 32);
        CHECK(poll.calls == 2);
    }

    SECTION("an object counts one unit per granule, the last partial")
    {
        // One root, and an array of CollectionPollItems granules less a byte: one poll, before its last.
        auto memory = HostHeapMemory {};
        auto world = World { memory };
        auto const length = static_cast<uint32_t>((CollectionPollItems * CollectionGranuleBytes) - 16 - 8);
        world.store.cells = { Value { arrayRef(world.allocate(Shape::ByteArray, length)) } };
        auto poll = ScriptedPoll {};
        auto context = world.context(poll);
        REQUIRE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, context));
        CHECK(poll.calls == 1);
    }

    SECTION("escaped exceptions count")
    {
        // CollectionPollItems escaped exceptions come first: the poll before the first root stops it.
        auto memory = HostHeapMemory {};
        auto world = World { memory };
        world.exceptions.escaped.assign(CollectionPollItems, 1);
        world.exceptions.payloads[1] = {};
        world.store.cells = { Value { structRef(world.leaf(1)) } };
        auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Once };
        auto context = world.context(poll);
        CHECK_FALSE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, context));
        CHECK(world.heap.usedBytes() == 0);
    }
}

TEST_CASE("CopyingCollector.collectionPollsChargeNoSteps")
{
    // A budget that a poll only reads, as PollSite::Collection's (D5): the collection charges it nothing,
    // and a spent one pauses it.
    class BudgetPoll final: public isoline::garbagecollection::ICollectionPoll
    {
      public:
        explicit BudgetPoll(uint64_t steps): steps { steps } {}

        [[nodiscard]] std::expected<void, CollectionStop> poll() override
        {
            ++calls;
            if (steps == 0)
                return std::unexpected { CollectionStop::StepLimitExceeded };
            return {};
        }

        uint64_t steps;
        uint64_t calls = 0;
    };

    auto memory = HostHeapMemory {};
    auto world = World { memory };
    buildShapes(world);
    auto budget = BudgetPoll { 1 };
    auto context = world.context(budget);
    auto const collector = makeCopyingCollector(FromSpace::Release);
    REQUIRE(collector->collect(CollectionCause::HeapFull, context));
    CHECK(budget.calls == 3);
    CHECK(budget.steps == 1);

    budget.steps = 0;
    CHECK(collector->collect(CollectionCause::HeapFull, context)
          == std::unexpected { CollectionStop::StepLimitExceeded });
    CHECK(collector->isPaused());
    // A host accessor's resume polls nothing, and completes it.
    auto const calls = budget.calls;
    REQUIRE(collector->resumeCollection(context, PollMode::None));
    CHECK(budget.calls == calls);
    CHECK_FALSE(collector->isPaused());
    checkShapes(world);
}

TEST_CASE("CopyingCollector.cellVisitedTwiceForwardedOnce")
{
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    world.registrations.cells = { Value { structRef(world.leaf(42)) } };
    world.registrations.visits = { 0, 0 };
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);

    REQUIRE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, context));
    // The second visit found a to-space offset and left it (D18): one copy, intact.
    CHECK(world.registrations.continued == 2);
    CHECK(world.heap.usedBytes() == 16);
    auto const root = refOf(world.registrations.cells[0]);
    CHECK(root.address == world.heap.activeHalfStart());
    CHECK(world.leafValue(root.address) == 42);
}

TEST_CASE("CopyingCollector.aliasedCellsCountedEachTime")
{
    auto const aliasedWorld = [](World& world) {
        world.registrations.cells = { Value { structRef(world.leaf(42)) } };
        world.registrations.visits.assign(CollectionPollItems + 904, 0);
    };

    SECTION("each visit of one cell is a unit")
    {
        auto memory = HostHeapMemory {};
        auto world = World { memory };
        aliasedWorld(world);
        auto poll = ScriptedPoll {};
        auto context = world.context(poll);
        REQUIRE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, context));
        CHECK(poll.calls == 1);
        CHECK(world.heap.usedBytes() == 16);
    }

    SECTION("the poll falls where the logical count puts it")
    {
        auto memory = HostHeapMemory {};
        auto world = World { memory };
        aliasedWorld(world);
        auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Once };
        auto context = world.context(poll);
        CHECK_FALSE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, context));
        CHECK(world.registrations.continued == CollectionPollItems);
    }
}

TEST_CASE("CopyingCollector.interruptPausesAndResumes")
{
    auto plainMemory = HostHeapMemory {};
    auto plain = World { plainMemory };
    buildShapes(plain);
    auto never = ScriptedPoll {};
    auto plainContext = plain.context(never);
    REQUIRE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, plainContext));
    REQUIRE(never.calls == 3);

    for (auto const stopAt: { 1U, 2U, 3U })
    {
        CAPTURE(stopAt);
        auto memory = HostHeapMemory {};
        auto world = World { memory };
        buildShapes(world);
        auto poll = ScriptedPoll { stopAt, ScriptedPoll::Repeat::Once };
        auto context = world.context(poll);
        auto const collector = makeCopyingCollector(FromSpace::Release);
        // It returns at the poll that stopped it: no poll after, the heap still in the collection.
        CHECK(collector->collect(CollectionCause::HeapFull, context)
              == std::unexpected { CollectionStop::Interrupted });
        CHECK(poll.calls == stopAt);
        CHECK(collector->isPaused());
        CHECK(world.heap.phase() == HeapPhase::Collecting);
        CHECK(world.exceptions.collections == 0);

        REQUIRE(collector->resumeCollection(context, PollMode::Polls));
        CHECK_FALSE(collector->isPaused());
        CHECK(world.heap.phase() == HeapPhase::Allocating);
        checkShapes(world);
        CHECK(world.activeBytes() == plain.activeBytes());
        CHECK(rootsOf(world) == rootsOf(plain));
    }

    SECTION("paused in an exception's payload")
    {
        auto const payloadWorld = [](World& world) {
            auto& payload = world.exceptions.payloads[1];
            for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 5'000 }))
                payload.emplace_back(structRef(world.leaf(index)));
            world.exceptions.escaped = { 1 };
        };
        auto uninterruptedMemory = HostHeapMemory {};
        auto uninterrupted = World { uninterruptedMemory };
        payloadWorld(uninterrupted);
        auto uninterruptedContext = uninterrupted.context(never);
        REQUIRE(makeCopyingCollector(FromSpace::Release)
                    ->collect(CollectionCause::HeapFull, uninterruptedContext));

        auto memory = HostHeapMemory {};
        auto world = World { memory };
        payloadWorld(world);
        auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Once };
        auto context = world.context(poll);
        auto const collector = makeCopyingCollector(FromSpace::Release);
        CHECK_FALSE(collector->collect(CollectionCause::HeapFull, context));
        REQUIRE(collector->resumeCollection(context, PollMode::Polls));
        CHECK(world.activeBytes() == uninterrupted.activeBytes());
        CHECK(world.exceptions.payloads == uninterrupted.exceptions.payloads);
    }

    SECTION("the frames of the trapped call unwound: what only they kept is floating garbage")
    {
        auto memory = HostHeapMemory {};
        auto world = World { memory };
        buildShapes(world);
        world.registrations.cells.emplace_back(structRef(world.leaf(77)));
        auto poll = ScriptedPoll { 2, ScriptedPoll::Repeat::Once };
        auto context = world.context(poll);
        auto const collector = makeCopyingCollector(FromSpace::Release);
        CHECK_FALSE(collector->collect(CollectionCause::HeapFull, context));
        world.registrations.cells.pop_back();
        REQUIRE(collector->resumeCollection(context, PollMode::Polls));
        checkShapes(world);
        CHECK(world.heap.usedBytes() == plain.heap.usedBytes() + 16);
    }
}

TEST_CASE("CopyingCollector.interruptAmongEscapedExceptions")
{
    // The escaped exceptions are walked first, each visit a unit: the first poll falls among them.
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    world.exceptions.payloads[1] = { Value { structRef(world.leaf(7)) } };
    world.exceptions.escaped.assign(CollectionPollItems + 10, 1);
    auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Once };
    auto context = world.context(poll);
    auto const collector = makeCopyingCollector(FromSpace::Release);

    CHECK(collector->collect(CollectionCause::HeapFull, context)
          == std::unexpected { CollectionStop::Interrupted });
    CHECK(poll.calls == 1);
    CHECK(collector->isPaused());
    CHECK(world.exceptions.collections == 0);

    REQUIRE(collector->resumeCollection(context, PollMode::Polls));
    CHECK(world.heap.phase() == HeapPhase::Allocating);
    CHECK(world.leafValue(refOf(world.exceptions.payloads[1][0]).address) == 7);
    CHECK(world.heap.usedBytes() == 16);
    CHECK_FALSE(world.exceptions.reclaimed.test(1));
    CHECK(world.exceptions.collections == 1);
}

TEST_CASE("CopyingCollector.resumeRevisitsForwardedRootsSafely")
{
    static constexpr auto Leaves = uint32_t { 5'000 };
    auto const leaves = [](World& world) {
        for (auto const index: std::views::iota(uint32_t { 0 }, Leaves))
            world.store.cells.emplace_back(structRef(world.leaf(index)));
    };
    auto const checkLeaves = [](World& world) {
        CHECK(world.heap.usedBytes() == uint64_t { Leaves } * 16);
        auto seen = std::set<HeapOffset> {};
        for (auto const index: std::views::iota(uint32_t { 0 }, Leaves))
        {
            auto const root = refOf(world.store.cells[index]);
            CHECK(root.address == world.heap.activeHalfStart() + (index * 16));
            CHECK(world.leafValue(root.address) == index);
            seen.insert(root.address);
        }
        CHECK(seen.size() == Leaves);
    };

    SECTION("paused among the roots: those forwarded are counted and left")
    {
        auto memory = HostHeapMemory {};
        auto world = World { memory };
        leaves(world);
        auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Once };
        auto context = world.context(poll);
        auto const collector = makeCopyingCollector(FromSpace::Release);
        CHECK_FALSE(collector->collect(CollectionCause::HeapFull, context));
        CHECK(world.heap.usedBytes() == CollectionPollItems * 16);
        REQUIRE(collector->resumeCollection(context, PollMode::Polls));
        checkLeaves(world);
    }

    SECTION("interrupted at every poll, it still completes")
    {
        auto memory = HostHeapMemory {};
        auto world = World { memory };
        leaves(world);
        auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Always };
        auto context = world.context(poll);
        auto const collector = makeCopyingCollector(FromSpace::Release);
        auto slices = 1;
        auto result = collector->collect(CollectionCause::HeapFull, context);
        while (!result && slices < 10)
        {
            ++slices;
            result = collector->resumeCollection(context, PollMode::Polls);
        }
        // The roots, then CollectionPollItems granules, then the rest.
        CHECK(result.has_value());
        CHECK(slices == 3);
        checkLeaves(world);
    }

    SECTION("resuming with nothing paused does nothing")
    {
        auto memory = HostHeapMemory {};
        auto world = World { memory };
        leaves(world);
        auto poll = ScriptedPoll {};
        auto context = world.context(poll);
        auto const collector = makeCopyingCollector(FromSpace::Release);
        REQUIRE(collector->resumeCollection(context, PollMode::Polls));
        CHECK(world.heap.phase() == HeapPhase::Allocating);
        CHECK(world.exceptions.collections == 0);
    }
}

TEST_CASE("CopyingCollector.resumeContinuesTheRootWalkAtItsCursor")
{
    // A table of a million i31s, interrupted at every poll: each slice visits CollectionPollItems entries
    // from where the one before stopped, and polls once.
    static constexpr auto Entries = uint32_t { 1'000'000 };
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    auto const garbage = world.leaf(13);
    auto table = TableSource {};
    table.cells.assign(Entries, Value { i31Ref(1) });
    auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Always };
    auto context = world.context(poll);
    context.roots.store = table;
    auto const collector = makeCopyingCollector(FromSpace::Release);

    auto const started = collector->collect(CollectionCause::HeapFull, context);
    REQUIRE_FALSE(started);
    // A probe behind the cursor: a slice that walked the table from its start again would copy the leaf.
    table.cells[0] = Value { structRef(garbage) };
    auto const slices = resumeToTheEnd(*collector, context, started);

    CHECK(slices == (Entries + CollectionPollItems - 1) / CollectionPollItems);
    CHECK(poll.calls == slices - 1);
    CHECK(table.walks == slices);
    CHECK(world.heap.usedBytes() == 0);
}

TEST_CASE("CopyingCollector.resumePastTheRootsWalksNoRoot")
{
    auto const walks = [](World const& world) {
        return world.store.walks + world.registrations.walks + world.host.walks + world.pending.walks;
    };

    SECTION("paused among the objects")
    {
        // The root, the array's granules, then the leaves: the first poll falls among the leaves.
        auto memory = HostHeapMemory {};
        auto world = World { memory };
        auto const array = world.allocate(Shape::RefArray, 5'000);
        for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 5'000 }))
            world.setField(array, elementAt(index), structRef(world.leaf(index)));
        world.store.cells = { Value { arrayRef(array) } };
        auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Once };
        auto context = world.context(poll);
        auto const collector = makeCopyingCollector(FromSpace::Release);
        CHECK_FALSE(collector->collect(CollectionCause::HeapFull, context));
        REQUIRE(walks(world) == 4);
        REQUIRE(collector->resumeCollection(context, PollMode::Polls));
        CHECK(walks(world) == 4);
        auto const moved = refOf(world.store.cells[0]).address;
        CHECK(world.leafValue(world.field(moved, elementAt(4'999)).address) == 4'999);
    }

    SECTION("paused in an exception's payload, twice")
    {
        // The escaped exception, then its payload: the first two polls fall in it, each slice continuing it.
        static constexpr auto Values = uint32_t { 10'000 };
        auto memory = HostHeapMemory {};
        auto world = World { memory };
        for (auto const index: std::views::iota(uint32_t { 0 }, Values))
            world.exceptions.payloads[1].emplace_back(structRef(world.leaf(index)));
        world.exceptions.escaped = { 1 };
        auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Always };
        auto context = world.context(poll);
        auto const collector = makeCopyingCollector(FromSpace::Release);
        auto const started = collector->collect(CollectionCause::HeapFull, context);
        REQUIRE_FALSE(started);
        REQUIRE(walks(world) == 4);
        auto const slices = resumeToTheEnd(*collector, context, started);
        CHECK(slices == ((1 + (2 * uint64_t { Values })) + CollectionPollItems - 1) / CollectionPollItems);
        CHECK(walks(world) == 4);
        CHECK(world.heap.usedBytes() == uint64_t { Values } * 16);
        for (auto const index: std::views::iota(uint32_t { 0 }, Values))
            CHECK(world.leafValue(refOf(world.exceptions.payloads[1][index]).address) == index);
    }
}

TEST_CASE("CopyingCollector.copiesALargeObjectGranuleByGranule")
{
    // An array of 100,000 references to leaves, interrupted at every poll: the array is copied a granule at a
    // time as the scan reaches it, so no slice does more than CollectionPollItems units, and the slice that
    // reaches an element copies it as it is then.
    static constexpr auto Elements = uint32_t { 100'000 };
    static constexpr auto MaxBytes = 256 * MinimumHalfBytes;
    auto const build = [](World& world) {
        auto const array = world.allocate(Shape::RefArray, Elements);
        for (auto const index: std::views::iota(uint32_t { 0 }, Elements))
            world.setField(array, elementAt(index), structRef(world.leaf(index)));
        world.store.cells = { Value { arrayRef(array) } };
        return array;
    };
    auto plainMemory = HostHeapMemory {};
    auto plain = World { plainMemory, MaxBytes };
    std::ignore = build(plain);
    auto never = ScriptedPoll {};
    auto plainContext = plain.context(never);
    REQUIRE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, plainContext));

    auto memory = HostHeapMemory {};
    auto world = World { memory, MaxBytes };
    auto const array = build(world);
    auto const firstLeaf = world.field(array, elementAt(0));
    auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Always };
    auto context = world.context(poll);
    auto const collector = makeCopyingCollector(FromSpace::Release);

    auto const started = collector->collect(CollectionCause::HeapFull, context);
    REQUIRE_FALSE(started);
    // The first slice: the root, then CollectionPollItems - 1 of the array's granules, whose elements' leaves
    // it copied; the array's place is taken whole.
    auto const arrayBytes = ArrayHeaderBytes + (uint64_t { Elements } * 8);
    auto const scanned = (((CollectionPollItems - 1) * CollectionGranuleBytes) - ArrayHeaderBytes) / 8;
    CHECK(world.heap.usedBytes() == arrayBytes + (scanned * 16));
    // A probe past the scan, in from-space: the slice that reaches the last element copies what it holds
    // then.
    world.setField(array, elementAt(Elements - 1), firstLeaf);
    auto const slices = resumeToTheEnd(*collector, context, started);

    auto const units = 1 + ((arrayBytes + CollectionGranuleBytes - 1) / CollectionGranuleBytes) + Elements;
    CHECK(slices == (units + CollectionPollItems - 1) / CollectionPollItems);
    CHECK(poll.calls == slices - 1);
    auto const moved = refOf(world.store.cells[0]).address;
    for (auto const index: std::views::iota(uint32_t { 0 }, Elements - 1))
    {
        if (world.leafValue(world.field(moved, elementAt(index)).address) != index)
            FAIL("element " << index << " does not refer to its own leaf");
    }
    CHECK(world.field(moved, elementAt(Elements - 1)) == world.field(moved, elementAt(0)));
    CHECK(world.heap.usedBytes() == plain.heap.usedBytes() - 16);
}

TEST_CASE("CopyingCollector.refusedReserveTrapsWithNothingMoved")
{
    // The memory refuses to-space.
    auto memory = KeepingHeapMemory {};
    auto world = World { memory };
    buildShapes(world);
    memory.refuse();
    auto const bytes = world.activeBytes();
    auto const roots = rootsOf(world);
    auto const payloads = world.exceptions.payloads;
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);
    auto const collector = makeCopyingCollector(FromSpace::Release);

    CHECK(collector->collect(CollectionCause::HeapFull, context)
          == std::unexpected { CollectionStop::ReservationRefused });
    CHECK_FALSE(collector->isPaused());
    CHECK(world.heap.phase() == HeapPhase::Allocating);
    CHECK(world.heap.activeHalf() == HeapHalf::A);
    CHECK(world.activeBytes() == bytes);
    CHECK(rootsOf(world) == roots);
    CHECK(world.exceptions.payloads == payloads);
    CHECK(world.exceptions.collections == 0);
    CHECK(poll.calls == 0);
}

TEST_CASE("CopyingCollector.survivorsOfExactlyHalfKeepTheHalf")
{
    // The half doubles only when survivors fill more than half of it: exactly half leaves it as it is.
    auto memory = KeepingHeapMemory {};
    auto world = World { memory, 8 * MinimumHalfBytes };
    world.store.cells = { Value {
        arrayRef(world.allocate(Shape::ByteArray, static_cast<uint32_t>((MinimumHalfBytes / 2) - 16))) } };
    REQUIRE(world.heap.bound() == MinimumHalfBytes);
    REQUIRE(world.heap.usedBytes() == MinimumHalfBytes / 2);
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);

    REQUIRE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, context));
    CHECK(world.heap.usedBytes() == MinimumHalfBytes / 2);
    CHECK(world.heap.bound() == MinimumHalfBytes);
}

TEST_CASE("CopyingCollector.collectionAtTheLimitReservesOnlyToSpace")
{
    // A half grown to its limit cannot double: a collection whose survivors fill more than half of it
    // reserves to-space, and nothing more.
    auto memory = KeepingHeapMemory {};
    auto world = World { memory, 2 * MinimumHalfBytes };
    world.store.cells = { Value { arrayRef(world.allocate(Shape::ByteArray, 40'000)) } };
    REQUIRE(world.heap.bound() == world.heap.halfLimit());
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);
    auto const reservations = memory.reservations;

    REQUIRE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, context));
    CHECK(world.heap.bound() == world.heap.halfLimit());
    CHECK(memory.reservations == reservations + 1);
    CHECK(memory.held == world.heap.halfLimit());
}

TEST_CASE("CopyingCollector.poisonedCollectionsLeadPastTheRetiredExtent")
{
    // Under FromSpace::Poison each collection's survivors start past every offset their half held when it
    // was retired, its gap included, as long as that lead and the survivors fit the half, and the pending
    // allocation still fits its limit. A 64 KiB half: a live array of 16,016 bytes, and 33,504 of garbage.
    static constexpr auto Live = uint64_t { 16'016 };
    static constexpr auto Retired = uint64_t { 49'520 };
    auto memory = HostHeapMemory {};
    auto world = World { memory, 2 * MinimumHalfBytes };
    world.store.cells = { Value {
        arrayRef(world.allocate(Shape::ByteArray, static_cast<uint32_t>(Live - 16))) } };
    std::ignore = world.allocate(Shape::ByteArray, static_cast<uint32_t>(Retired - Live - 16));
    std::memset(world.heap.at(refOf(world.store.cells[0]).address) + ArrayHeaderBytes, 0x5A, Live - 16);
    REQUIRE(world.heap.usedBytes() == Retired);
    REQUIRE(world.heap.bound() == MinimumHalfBytes);
    REQUIRE(world.heap.halfLimit() == MinimumHalfBytes);
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);
    auto const collector = makeCopyingCollector(FromSpace::Poison);
    auto const collect = [&] {
        REQUIRE(collector->collect(CollectionCause::Stress, context));
        CHECK(world.heap.usedBytes() == Live);
        auto const array = refOf(world.store.cells[0]).address;
        CHECK(array == world.heap.activeHalfStart() + world.heap.gapBytes());
        CHECK(std::to_integer<int>(world.heap.at(array)[ArrayHeaderBytes + Live - 17]) == 0x5A);
        return world.heap.gapBytes();
    };

    // The first collection's to-space was never retired.
    CHECK(collect() == 0);
    SECTION("each lead is the extent its half was retired with, while it fits")
    {
        // 49,520 retired and 16,016 survivors fill the half exactly: it fits.
        CHECK(collect() == Retired);
        CHECK(collect() == Live);
        // That half was retired holding its gap and its survivors, the whole half: no room is left past it.
        CHECK(collect() == 0);
        CHECK(collect() == 2 * Live);
    }
    SECTION("a pending allocation the lead would leave past the limit takes it")
    {
        context.pendingBytes = 8;
        CHECK(collect() == 0);
    }
}

TEST_CASE("CopyingCollector.resumeContinuesInALaterRootCategory")
{
    // Three leaves in the store, then a table of 3 x CollectionPollItems i31s registered, interrupted at
    // every poll: the store is walked once, and each slice continues the table where the one before stopped.
    static constexpr auto Entries = uint32_t { 3 * CollectionPollItems };
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    world.store.cells = { Value { structRef(world.leaf(1)) },
                          Value { structRef(world.leaf(2)) },
                          Value { structRef(world.leaf(3)) } };
    auto table = TableSource {};
    table.cells.assign(Entries, Value { i31Ref(1) });
    auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Always };
    auto context = world.context(poll);
    context.roots.registrations = table;
    auto const collector = makeCopyingCollector(FromSpace::Release);

    auto const units = uint64_t { 3 + Entries + 3 };
    auto const expected = (units + CollectionPollItems - 1) / CollectionPollItems;
    auto const slices =
        resumeAtMost(*collector, context, collector->collect(CollectionCause::HeapFull, context), 10);
    CHECK(slices == expected);
    CHECK(world.store.walks == 1);
    CHECK(table.walks == slices);
    CHECK(world.heap.usedBytes() == uint64_t { 3 } * 16);
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 3 }))
        CHECK(world.leafValue(refOf(world.store.cells[index]).address) == index + 1);
}

TEST_CASE("CopyingCollector.wholeGranulesCountOnce")
{
    // One root, and an array of exactly CollectionPollItems - 1 granules: CollectionPollItems units, and so
    // no poll; its last granule is a whole one, counted once.
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    auto const length = static_cast<uint32_t>(((CollectionPollItems - 1) * CollectionGranuleBytes) - 16);
    world.store.cells = { Value { arrayRef(world.allocate(Shape::ByteArray, length)) } };
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);
    REQUIRE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, context));
    CHECK(poll.calls == 0);
}

TEST_CASE("CopyingCollector.sliceTracesNoFieldPastItsLastGranule")
{
    // A Wide struct, then CollectionPollItems - 2 i31s, as roots: the first poll falls after the struct's
    // first granule, so the slice stops just before its last field, at the start of its second. To-space
    // comes filled with a reference to a dead leaf, as reused memory would be: a slice that traced that field
    // before copying it would keep the leaf.
    auto memory = FilledHeapMemory {};
    auto world = World { memory };
    auto const wide = world.allocate(Shape::Wide);
    world.setField(wide, WideLastField, structRef(world.leaf(64)));
    auto const dead = world.leaf(99);
    world.store.cells = { Value { structRef(wide) } };
    world.store.cells.resize(CollectionPollItems - 1, Value { i31Ref(1) });
    memory.fill = isoline::runtime::referenceWord(structRef(dead));
    auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Once };
    auto context = world.context(poll);
    auto const collector = makeCopyingCollector(FromSpace::Release);

    auto const started = collector->collect(CollectionCause::HeapFull, context);
    REQUIRE_FALSE(started);
    CHECK(resumeAtMost(*collector, context, started, 3) == 2);
    CHECK(world.heap.usedBytes() == 72 + 16);
    auto const moved = refOf(world.store.cells[0]).address;
    CHECK(world.leafValue(world.field(moved, WideLastField).address) == 64);
}

TEST_CASE("CopyingCollector.eachCollectionStartsItsExceptionsAfresh")
{
    // An escaped exception holds the only reference to a leaf; once the host drops it, the next collection
    // reclaims both, whatever the one before reached.
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    world.exceptions.payloads[1] = { Value { structRef(world.leaf(7)) } };
    world.exceptions.escaped = { 1 };
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);
    auto const collector = makeCopyingCollector(FromSpace::Release);

    REQUIRE(collector->collect(CollectionCause::HeapFull, context));
    CHECK(world.heap.usedBytes() == 16);
    CHECK_FALSE(world.exceptions.reclaimed.test(1));
    world.exceptions.escaped.clear();
    REQUIRE(collector->collect(CollectionCause::HeapFull, context));
    CHECK(world.heap.usedBytes() == 0);
    CHECK(world.exceptions.reclaimed.test(1));
}

TEST_CASE("Contract.CopyingCollector.collectOnlyWhenIdle", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    buildShapes(world);
    auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Once };
    auto context = world.context(poll);
    auto const collector = makeCopyingCollector(FromSpace::Release);
    std::ignore = collector->collect(CollectionCause::HeapFull, context);
    std::ignore = collector->collect(CollectionCause::HeapFull, context);
    FAIL("SURVIVED: a collection started over a paused one");
}

TEST_CASE("Contract.CopyingCollector.resumeBeforeTheMutator", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    buildShapes(world);
    auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Once };
    auto context = world.context(poll);
    auto const collector = makeCopyingCollector(FromSpace::Release);
    std::ignore = collector->collect(CollectionCause::HeapFull, context);
    // The mutator allocates without resuming the collection first (D7's resume-first rule broken).
    std::ignore = world.leaf(1);
    std::ignore = collector->resumeCollection(context, PollMode::Polls);
    FAIL("SURVIVED: a collection resumed after the mutator ran");
}
