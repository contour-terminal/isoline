// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <vector>

#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/garbagecollection/HeapMemory.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/testing/HeapShapes.hpp>
#include <isoline/garbagecollection/testing/RecordingBarrier.hpp>
#include <isoline/garbagecollection/testing/StressCollector.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::garbagecollection::arrayBytes;
using isoline::garbagecollection::BarrierKind;
using isoline::garbagecollection::CollectionCause;
using isoline::garbagecollection::CollectionPollItems;
using isoline::garbagecollection::CollectionSchedule;
using isoline::garbagecollection::CollectionTrigger;
using isoline::garbagecollection::CollectorTraits;
using isoline::garbagecollection::FromSpace;
using isoline::garbagecollection::FromSpacePoison;
using isoline::garbagecollection::HeapHalf;
using isoline::garbagecollection::HeapOffset;
using isoline::garbagecollection::HostHeapMemory;
using isoline::garbagecollection::ICollector;
using isoline::garbagecollection::makeCopyingCollector;
using isoline::garbagecollection::makeNullCollector;
using isoline::garbagecollection::MinimumHalfBytes;
using isoline::garbagecollection::MovesObjects;
using isoline::garbagecollection::PollMode;
using isoline::garbagecollection::testing::makeStressCollector;
using isoline::garbagecollection::testing::RecordedStore;
using isoline::garbagecollection::testing::RecordingBarrier;
using isoline::garbagecollection::testing::StressBudget;
using isoline::garbagecollection::testing::StressCollector;
using isoline::garbagecollection::testing::shapes::arrayRef;
using isoline::garbagecollection::testing::shapes::FirstField;
using isoline::garbagecollection::testing::shapes::KeepingHeapMemory;
using isoline::garbagecollection::testing::shapes::refOf;
using isoline::garbagecollection::testing::shapes::ScriptedPoll;
using isoline::garbagecollection::testing::shapes::Shape;
using isoline::garbagecollection::testing::shapes::structRef;
using isoline::garbagecollection::testing::shapes::World;
using isoline::runtime::Value;

namespace
{

/// The u32 at @p at.
[[nodiscard]] uint32_t wordAt(std::byte const* at) noexcept
{
    auto word = uint32_t { 0 };
    std::memcpy(&word, at, sizeof(word));
    return word;
}

/// A safepoint as a store meets one (D5): a collector scheduled at every safepoint collects there, with
/// CollectionCause::Stress, and the trigger learns of it.
void safepoint(ICollector& collector, World& world, CollectionTrigger& trigger)
{
    if (collector.traits().schedule != CollectionSchedule::EverySafepoint)
        return;
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);
    REQUIRE(collector.collect(CollectionCause::Stress, context));
    trigger.recordCollection(CollectionCause::Stress, world.heap.usedBytes());
}

/// Allocates @p count leaves, each kept by a store root, with a safepoint before each, collecting for real
/// whenever @p trigger is due: the allocations, by index, at which real collections ran.
[[nodiscard]] std::vector<uint32_t> allocateLeaves(ICollector& collector, uint32_t count)
{
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    auto trigger = CollectionTrigger { 256 };
    auto real = std::vector<uint32_t> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, count))
    {
        safepoint(collector, world, trigger);
        world.store.cells.emplace_back(structRef(world.leaf(index)));
        trigger.recordAllocation(16);
        if (trigger.isDue())
        {
            auto poll = ScriptedPoll {};
            auto context = world.context(poll);
            REQUIRE(collector.collect(CollectionCause::HeapFull, context));
            trigger.recordCollection(CollectionCause::HeapFull, world.heap.usedBytes());
            real.push_back(index);
        }
    }
    for (auto const index: std::views::iota(uint32_t { 0 }, count))
        CHECK(world.leafValue(refOf(world.store.cells[index]).address) == index);
    return real;
}

/// Allocates an array of @p shape and @p length as a store's slow path does (D4, D5): a safepoint first, then
/// a bump, a growth, and once the heap refuses to grow, a real collection with the allocation pending and
/// one more try. The array is kept by a store root.
/// @return Whether it was allocated.
[[nodiscard]] bool allocateAsAStore(ICollector& collector, World& world, Shape shape, uint32_t length)
{
    auto trigger = CollectionTrigger { uint64_t { 1 } << 30 };
    safepoint(collector, world, trigger);
    auto const bytes = arrayBytes(world.layouts.of(shape), length);
    auto const place = [&] -> std::optional<HeapOffset> {
        if (auto const offset = world.heap.tryBump(bytes))
            return offset;
        if (!world.heap.grow(bytes))
            return std::nullopt;
        return world.heap.tryBump(bytes);
    };
    auto offset = place();
    if (!offset)
    {
        auto poll = ScriptedPoll {};
        auto context = world.context(poll);
        context.pendingBytes = bytes;
        REQUIRE(collector.collect(CollectionCause::HeapFull, context));
        offset = place();
    }
    if (!offset)
        return false;
    world.initialize(*offset, shape, length);
    world.store.cells.emplace_back(arrayRef(*offset));
    return true;
}

} // namespace

TEST_CASE("StressCollector.poisonsFromSpace")
{
    auto memory = KeepingHeapMemory {};
    auto world = World { memory };
    auto const box = world.allocate(Shape::Box);
    world.setField(box, FirstField, structRef(world.leaf(42)));
    world.store.cells = { Value { structRef(box) } };
    auto const* const stale = world.heap.at(box);
    auto const fromSpace = std::span(world.heap.base(), static_cast<std::size_t>(world.heap.bound()));
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);

    REQUIRE(makeStressCollector()->collect(CollectionCause::Stress, context));
    // The memory kept the released half: a stale offset reads the poison, every word of it, where under ASan
    // with the host's memory it would abort (StressCollector.staleReadAborts).
    CHECK(wordAt(stale) == FromSpacePoison);
    CHECK(wordAt(stale + FirstField) == FromSpacePoison);
    for (auto const word: std::views::iota(std::size_t { 0 }, fromSpace.size() / sizeof(uint32_t)))
        CHECK(wordAt(fromSpace.data() + (word * sizeof(uint32_t))) == FromSpacePoison);
    auto const moved = refOf(world.store.cells[0]).address;
    CHECK(world.leafValue(world.field(moved, FirstField).address) == 42);

    // A collector that releases from-space leaves it as it was.
    auto const* const unpoisoned = world.heap.at(moved);
    REQUIRE(makeCopyingCollector(FromSpace::Release)->collect(CollectionCause::HeapFull, context));
    CHECK(wordAt(unpoisoned) != FromSpacePoison);
}

TEST_CASE("StressCollector.staleReadAborts", "[.asan]")
{
    // Run only under ASan (tests/CMakeLists.txt): the stale read is of freed memory, which ASan reports.
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    auto const leaf = world.leaf(42);
    world.store.cells = { Value { structRef(leaf) } };
    auto const* const stale = world.heap.at(leaf);
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);
    REQUIRE(makeStressCollector()->collect(CollectionCause::Stress, context));
    CHECK(wordAt(stale) == FromSpacePoison);
    FAIL("SURVIVED: a stale read of a released from-space");
}

TEST_CASE("StressCollector.staleOffsetAcrossTwoFlipsReadsPoison")
{
    // Two flips bring to-space back to the same half: its survivors start past every offset the half held
    // before, so an offset held across both reads the poison rather than a live object.
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    auto stale = std::vector<HeapOffset> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 5 }))
    {
        stale.push_back(world.leaf(index));
        world.store.cells.emplace_back(structRef(stale.back()));
    }
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);
    auto const collector = makeStressCollector();

    REQUIRE(collector->collect(CollectionCause::Stress, context));
    REQUIRE(collector->collect(CollectionCause::Stress, context));
    REQUIRE(world.heap.activeHalf() == HeapHalf::A);
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 5 }))
    {
        CAPTURE(index);
        CHECK(wordAt(world.heap.at(stale[index])) == FromSpacePoison);
        CHECK(world.leafValue(refOf(world.store.cells[index]).address) == index);
    }
    // What the mutator allocates next lands past the survivors, so past the stale offsets too.
    CHECK(world.leaf(9) > stale.back());
}

TEST_CASE("StressCollector.collectsAtEverySafepoint")
{
    auto const stress = makeStressCollector();
    CHECK(stress->traits()
          == CollectorTraits { .moves = MovesObjects::Yes,
                               .barrier = BarrierKind::None,
                               .schedule = CollectionSchedule::EverySafepoint });
    // Production collectors collect only when asked for a reason.
    CHECK(makeCopyingCollector(FromSpace::Release)->traits().schedule == CollectionSchedule::Trigger);
    CHECK(makeNullCollector()->traits().schedule == CollectionSchedule::Trigger);

    auto memory = HostHeapMemory {};
    auto world = World { memory };
    auto trigger = CollectionTrigger { uint64_t { 1 } << 30 };
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 8 }))
    {
        auto const half = world.heap.activeHalf();
        safepoint(*stress, world, trigger);
        // Every safepoint moved every object to the other half.
        CHECK(world.heap.activeHalf() != half);
        CHECK(world.heap.usedBytes() == uint64_t { index } * 16);
        for (auto const& cell: world.store.cells)
            CHECK(world.heap.isInToSpace(refOf(cell).address));
        world.store.cells.emplace_back(structRef(world.leaf(index)));
    }
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 8 }))
        CHECK(world.leafValue(refOf(world.store.cells[index]).address) == index);

    // It passes pauses and resumes through.
    auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Once };
    auto context = world.context(poll);
    world.store.visits.assign(5'000, 0);
    CHECK_FALSE(stress->collect(CollectionCause::Stress, context));
    CHECK(stress->isPaused());
    REQUIRE(stress->resumeCollection(context, PollMode::None));
    CHECK_FALSE(stress->isPaused());
}

TEST_CASE("StressCollector.leavesTheTriggerCounterAlone")
{
    // A stress collection at every safepoint leaves the count as a plain run has it (D5): the same real
    // collections, at the same allocations.
    auto const plain = makeCopyingCollector(FromSpace::Release);
    auto const stress = makeStressCollector();
    auto const plainCollections = allocateLeaves(*plain, 200);
    CHECK(plainCollections.size() >= 2);
    CHECK(allocateLeaves(*stress, 200) == plainCollections);
}

TEST_CASE("StressCollector.passesNearTheLimitAsAPlainRunDoes")
{
    // A stress run's gap must not cost an allocation the room a plain run has
    // (CollectionContext::pendingBytes): 20 KiB, a leaf and then 40 KiB live fit a half of 64 KiB, though not
    // behind the 20 KiB the gap retires.
    auto const run = [](ICollector& collector) {
        auto memory = HostHeapMemory {};
        auto world = World { memory, 2 * MinimumHalfBytes };
        auto const allocated = allocateAsAStore(collector, world, Shape::ByteArray, 20'000)
                               && allocateAsAStore(collector, world, Shape::ByteArray, 0)
                               && allocateAsAStore(collector, world, Shape::ByteArray, 40'000);
        return allocated && world.heap.usedBytes() == uint64_t { 20'016 + 16 + 40'016 };
    };
    CHECK(run(*makeCopyingCollector(FromSpace::Release)));
    CHECK(run(*makeStressCollector()));
}

TEST_CASE("StressCollector.stopsAtItsBudget")
{
    // P20a's campaign: a stress collection at every safepoint, over tens of thousands of roots, took inputs
    // past the fuzz timeout, as stress collections charge no steps (D5). A budget bounds them: each costs one
    // CollectionPollItems, and one more per poll its slices make; once it is spent, the collector collects at
    // no safepoint, but still whenever the store asks for a reason, as a plain run's does.
    auto stress = StressCollector { makeCopyingCollector(FromSpace::Poison),
                                    StressBudget { .units = (3 * CollectionPollItems) + 1 } };
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    auto trigger = CollectionTrigger { uint64_t { 1 } << 30 };
    world.store.cells.emplace_back(structRef(world.leaf(7)));
    for ([[maybe_unused]] auto const index: std::views::iota(0, 3))
    {
        auto const half = world.heap.activeHalf();
        CHECK(stress.traits().schedule == CollectionSchedule::EverySafepoint);
        safepoint(stress, world, trigger);
        CHECK(world.heap.activeHalf() != half);
    }
    CHECK(stress.spentUnits() == 3 * CollectionPollItems);
    CHECK(stress.isSpent());
    CHECK(stress.traits().schedule == CollectionSchedule::Trigger);
    auto const half = world.heap.activeHalf();
    safepoint(stress, world, trigger);
    CHECK(world.heap.activeHalf() == half);
    // A stress collection asked for all the same collects nothing.
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);
    REQUIRE(stress.collect(CollectionCause::Stress, context));
    CHECK(world.heap.activeHalf() == half);
    // A real one still collects, and spends nothing.
    REQUIRE(stress.collect(CollectionCause::HeapFull, context));
    CHECK(world.heap.activeHalf() != half);
    CHECK(stress.spentUnits() == 3 * CollectionPollItems);
    CHECK(world.leafValue(refOf(world.store.cells.front()).address) == 7);

    // Each poll of a stress collection, a resumed slice's too, costs one CollectionPollItems more.
    auto wide = StressCollector { makeCopyingCollector(FromSpace::Poison), StressBudget {} };
    world.store.visits.assign(5'000, 0);
    REQUIRE(wide.collect(CollectionCause::Stress, context));
    CHECK(wide.spentUnits() == 2 * CollectionPollItems);
    world.store.visits.assign(9'000, 0);
    auto interrupted = ScriptedPoll { 1, ScriptedPoll::Repeat::Once };
    auto pausing = world.context(interrupted);
    CHECK_FALSE(wide.collect(CollectionCause::Stress, pausing));
    REQUIRE(wide.isPaused());
    CHECK(wide.spentUnits() == 4 * CollectionPollItems);
    REQUIRE(wide.resumeCollection(context, PollMode::Polls));
    CHECK(wide.spentUnits() == 5 * CollectionPollItems);
    // Unbudgeted, it never runs out.
    CHECK_FALSE(StressCollector { makeCopyingCollector(FromSpace::Poison) }.isSpent());
}

TEST_CASE("RecordingBarrier.recordsEveryStoreInOrder")
{
    auto barrier = RecordingBarrier { makeCopyingCollector(FromSpace::Release) };
    CHECK(barrier.traits()
          == CollectorTraits { .moves = MovesObjects::Yes,
                               .barrier = BarrierKind::Recording,
                               .schedule = CollectionSchedule::Trigger });
    barrier.recordStore(8, 16);
    barrier.recordStore(40, 8);
    auto const expected =
        std::vector<RecordedStore> { { .object = 8, .fieldOffset = 16 }, { .object = 40, .fieldOffset = 8 } };
    CHECK(std::ranges::equal(barrier.stores(), expected));

    // It collects through the collector it decorates.
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    world.store.cells = { Value { structRef(world.leaf(5)) } };
    auto poll = ScriptedPoll { 1, ScriptedPoll::Repeat::Once };
    auto context = world.context(poll);
    world.store.visits.assign(5'000, 0);
    CHECK_FALSE(barrier.collect(CollectionCause::HeapFull, context));
    CHECK(barrier.isPaused());
    REQUIRE(barrier.resumeCollection(context, PollMode::Polls));
    CHECK_FALSE(barrier.isPaused());
    CHECK(world.heap.activeHalf() == HeapHalf::B);
    CHECK(world.leafValue(refOf(world.store.cells[0]).address) == 5);
}
