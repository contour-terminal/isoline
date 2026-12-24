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
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/garbagecollection/HeapMemory.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/garbagecollection/testing/HeapShapes.hpp>

using isoline::garbagecollection::BarrierKind;
using isoline::garbagecollection::CollectionCause;
using isoline::garbagecollection::CollectionCauseTable;
using isoline::garbagecollection::CollectionPollItems;
using isoline::garbagecollection::CollectionSchedule;
using isoline::garbagecollection::CollectionStop;
using isoline::garbagecollection::CollectionTrigger;
using isoline::garbagecollection::CollectorKind;
using isoline::garbagecollection::CollectorTable;
using isoline::garbagecollection::CollectorTraits;
using isoline::garbagecollection::HeapOffset;
using isoline::garbagecollection::HeapPhase;
using isoline::garbagecollection::HostHeapMemory;
using isoline::garbagecollection::makeNullCollector;
using isoline::garbagecollection::MovesObjects;
using isoline::garbagecollection::PollMode;
using isoline::garbagecollection::TriggerReset;
using isoline::garbagecollection::testing::shapes::exnRef;
using isoline::garbagecollection::testing::shapes::FirstField;
using isoline::garbagecollection::testing::shapes::refOf;
using isoline::garbagecollection::testing::shapes::ScriptedPoll;
using isoline::garbagecollection::testing::shapes::Shape;
using isoline::garbagecollection::testing::shapes::structRef;
using isoline::garbagecollection::testing::shapes::World;
using isoline::runtime::Value;

namespace
{

/// The traits each collector is expected to have, by CollectorKind.
[[nodiscard]] CollectorTraits expectedTraits(CollectorKind kind) noexcept
{
    switch (kind)
    {
        case CollectorKind::Copying:
            return { .moves = MovesObjects::Yes,
                     .barrier = BarrierKind::None,
                     .schedule = CollectionSchedule::Trigger };
        case CollectorKind::None: break;
    }
    return { .moves = MovesObjects::No,
             .barrier = BarrierKind::None,
             .schedule = CollectionSchedule::Trigger };
}

} // namespace

TEST_CASE("NullCollector.neverReclaimsAnObject")
{
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    // A box held by a root, one by nothing; each refers to an exception, and a third exception nothing
    // reaches.
    auto const held = world.allocate(Shape::Box);
    auto const dropped = world.allocate(Shape::Box);
    world.setField(held, FirstField, exnRef(1));
    world.setField(dropped, FirstField, exnRef(2));
    world.exceptions.payloads = { { 0, {} }, { 1, {} }, { 2, {} }, { 3, {} } };
    world.store.cells = { structRef(held), exnRef(0) };
    auto const before = world.activeBytes();
    auto const used = world.heap.usedBytes();
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);
    auto const collector = makeNullCollector();
    CHECK(collector->traits() == expectedTraits(CollectorKind::None));

    // Whatever the cause, no object moves or goes; every exception a root or an object reaches stays.
    for (auto const cause: { CollectionCause::HeapFull,
                             CollectionCause::ExceptionArenaFull,
                             CollectionCause::HostRequest,
                             CollectionCause::Stress,
                             CollectionCause::Resume })
    {
        CHECK(collector->collect(cause, context).has_value());
        CHECK_FALSE(collector->isPaused());
    }
    for (auto const mode: { PollMode::None, PollMode::Polls })
        CHECK(collector->resumeCollection(context, mode).has_value());

    CHECK(world.heap.phase() == HeapPhase::Allocating);
    CHECK(world.heap.usedBytes() == used);
    CHECK(world.activeBytes() == before);
    CHECK(refOf(world.store.cells[0]) == structRef(held));
    CHECK(world.exceptions.collections == 5);
    CHECK_FALSE(world.exceptions.reclaimed[0]);
    CHECK_FALSE(world.exceptions.reclaimed[1]);
    CHECK_FALSE(world.exceptions.reclaimed[2]); // Its box is unreachable, but the null collector keeps it.
    CHECK(world.exceptions.reclaimed[3]);
}

TEST_CASE("NullCollector.stoppedCollectionReclaimsNothing")
{
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    world.exceptions.payloads = { { 0, {} }, { 1, {} } };
    world.store.cells.assign(CollectionPollItems + 1, Value { exnRef(0) });
    auto stopping = ScriptedPoll { 1, ScriptedPoll::Repeat::Once, CollectionStop::StepLimitExceeded };
    auto context = world.context(stopping);
    auto const collector = makeNullCollector();

    // Abandoned as P3's sweep was: nothing reclaimed, nothing left paused, nothing left reached.
    auto const stopped = collector->collect(CollectionCause::ExceptionArenaFull, context);
    REQUIRE_FALSE(stopped.has_value());
    CHECK(stopped.error() == CollectionStop::StepLimitExceeded);
    CHECK_FALSE(collector->isPaused());
    CHECK(world.exceptions.abandoned == 1);
    CHECK(world.exceptions.collections == 0);
    CHECK(world.exceptions.reclaimed.none());

    // The next one starts afresh and completes.
    auto poll = ScriptedPoll {};
    auto again = world.context(poll);
    REQUIRE(collector->collect(CollectionCause::ExceptionArenaFull, again).has_value());
    CHECK_FALSE(world.exceptions.reclaimed[0]);
    CHECK(world.exceptions.reclaimed[1]);
}

TEST_CASE("NullCollector.reachesThroughArrayElements")
{
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    // An array of references to exceptions 1 and 2, and an array of bytes that refers to nothing; no root.
    auto const& layout = world.layouts.of(Shape::RefArray);
    auto const references = world.allocate(Shape::RefArray, 2);
    world.setField(references, layout.fixedBytes, exnRef(1));
    world.setField(references, layout.fixedBytes + layout.elementBytes, exnRef(2));
    std::ignore = world.allocate(Shape::ByteArray, 3);
    world.exceptions.payloads = { { 0, {} }, { 1, {} }, { 2, {} } };
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);
    auto const collector = makeNullCollector();

    REQUIRE(collector->collect(CollectionCause::ExceptionArenaFull, context).has_value());
    CHECK(world.exceptions.reclaimed[0]);
    CHECK_FALSE(world.exceptions.reclaimed[1]);
    CHECK_FALSE(world.exceptions.reclaimed[2]);
}

TEST_CASE("NullCollector.stopsInsideTheObjectWalk")
{
    // A poll that stops the walk while it visits the fields of an object, of a struct's or an array's.
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    world.exceptions.payloads = { { 0, {} } };
    SECTION("struct fields")
    {
        for ([[maybe_unused]] auto const box: std::views::iota(uint64_t { 0 }, CollectionPollItems + 1))
            world.setField(world.allocate(Shape::Box), FirstField, exnRef(0));
    }
    SECTION("array elements")
    {
        auto const& layout = world.layouts.of(Shape::RefArray);
        auto const length = static_cast<uint32_t>(CollectionPollItems + 1);
        auto const array = world.allocate(Shape::RefArray, length);
        for (auto const element: std::views::iota(uint32_t { 0 }, length))
            world.setField(array, layout.fixedBytes + (element * layout.elementBytes), exnRef(0));
    }
    auto stopping = ScriptedPoll { 1, ScriptedPoll::Repeat::Once, CollectionStop::StepLimitExceeded };
    auto context = world.context(stopping);
    auto const collector = makeNullCollector();

    auto const stopped = collector->collect(CollectionCause::ExceptionArenaFull, context);
    REQUIRE_FALSE(stopped.has_value());
    CHECK(stopped.error() == CollectionStop::StepLimitExceeded);
    CHECK(world.exceptions.abandoned == 1);
    CHECK(world.exceptions.reclaimed.none());
}

TEST_CASE("NullCollector.reachesThroughEveryPayloadAfresh")
{
    // Escaped exceptions 1 and 2, the payload of the second holding exception 3: every reached exception's
    // payload is visited, the last one's too. Once the host drops them, the next collection reaches none of
    // them, whatever the one before reached.
    auto memory = HostHeapMemory {};
    auto world = World { memory };
    world.exceptions.payloads = { { 0, {} }, { 1, {} }, { 2, { Value { exnRef(3) } } }, { 3, {} } };
    world.exceptions.escaped = { 1, 2 };
    auto poll = ScriptedPoll {};
    auto context = world.context(poll);
    auto const collector = makeNullCollector();

    REQUIRE(collector->collect(CollectionCause::ExceptionArenaFull, context).has_value());
    CHECK(world.exceptions.reclaimed[0]);
    CHECK_FALSE(world.exceptions.reclaimed[1]);
    CHECK_FALSE(world.exceptions.reclaimed[2]);
    CHECK_FALSE(world.exceptions.reclaimed[3]);

    world.exceptions.escaped.clear();
    REQUIRE(collector->collect(CollectionCause::ExceptionArenaFull, context).has_value());
    CHECK(world.exceptions.reclaimed[1]);
    CHECK(world.exceptions.reclaimed[2]);
    CHECK(world.exceptions.reclaimed[3]);
}

TEST_CASE("Collector.tableRowsBuildTheirCollector")
{
    auto names = std::set<std::string_view> {};
    for (auto const& row: CollectorTable)
    {
        CHECK_FALSE(row.name.empty());
        CHECK(names.insert(row.name).second);
        REQUIRE(row.factory != nullptr);
        auto const collector = row.factory();
        REQUIRE(collector != nullptr);
        CHECK(collector->traits() == expectedTraits(row.kind));
        CHECK_FALSE(collector->isPaused());
    }
    CHECK(names.size() == CollectorTable.size());
}

TEST_CASE("CollectionTrigger.realCollectionsRestartTheCount")
{
    // Only the collections a full heap or arena asks for are real: a host's and a stress collection keep the
    // count, as does a resume, whose first cause decides.
    for (auto const& row: CollectionCauseTable)
    {
        CHECK_FALSE(row.name.empty());
        auto const real =
            row.cause == CollectionCause::HeapFull || row.cause == CollectionCause::ExceptionArenaFull;
        CHECK(row.trigger == (real ? TriggerReset::Resets : TriggerReset::Keeps));
    }

    auto trigger = CollectionTrigger { 100 };
    trigger.recordAllocation(99);
    CHECK_FALSE(trigger.isDue());
    CHECK(trigger.bytesUntilDue() == 1);
    trigger.recordAllocation(1);
    CHECK(trigger.isDue());
    // Due, it leaves generated code no bytes to allocate inline (runtime::GcHeapView::limit).
    CHECK(trigger.bytesUntilDue() == 0);
    for (auto const cause: { CollectionCause::HostRequest, CollectionCause::Stress, CollectionCause::Resume })
    {
        trigger.recordCollection(cause, 0);
        CHECK(trigger.allocatedBytes() == 100);
        CHECK(trigger.isDue());
    }
    // A real collection restarts it, due again after the minimum or the live bytes, whichever is more.
    trigger.recordCollection(CollectionCause::HeapFull, 40);
    CHECK(trigger.allocatedBytes() == 0);
    trigger.recordAllocation(100);
    CHECK(trigger.isDue());
    trigger.recordCollection(CollectionCause::ExceptionArenaFull, 300);
    trigger.recordAllocation(299);
    CHECK_FALSE(trigger.isDue());
    trigger.recordAllocation(1);
    CHECK(trigger.isDue());
}
