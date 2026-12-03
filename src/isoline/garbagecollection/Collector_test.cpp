// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <set>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/garbagecollection/HeapMemory.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/Roots.hpp>

using isoline::garbagecollection::BarrierKind;
using isoline::garbagecollection::CollectionCause;
using isoline::garbagecollection::CollectionCauseTable;
using isoline::garbagecollection::CollectionContext;
using isoline::garbagecollection::CollectionSchedule;
using isoline::garbagecollection::CollectionStop;
using isoline::garbagecollection::CollectionTrigger;
using isoline::garbagecollection::CollectorKind;
using isoline::garbagecollection::CollectorTable;
using isoline::garbagecollection::CollectorTraits;
using isoline::garbagecollection::ExceptionReach;
using isoline::garbagecollection::Heap;
using isoline::garbagecollection::HeapOffset;
using isoline::garbagecollection::HeapPhase;
using isoline::garbagecollection::HostHeapMemory;
using isoline::garbagecollection::ICollectionPoll;
using isoline::garbagecollection::IExceptionSpace;
using isoline::garbagecollection::IObjectLayouts;
using isoline::garbagecollection::IRootSource;
using isoline::garbagecollection::makeNullCollector;
using isoline::garbagecollection::MinimumHalfBytes;
using isoline::garbagecollection::MovesObjects;
using isoline::garbagecollection::ObjectLayout;
using isoline::garbagecollection::PollMode;
using isoline::garbagecollection::RootSources;
using isoline::garbagecollection::RootVisitor;
using isoline::garbagecollection::RootWalk;
using isoline::garbagecollection::TriggerReset;

namespace
{

/// A root source that counts its visits.
class CountingSource final: public IRootSource
{
  public:
    [[nodiscard]] RootWalk visitRoots(RootVisitor& /*visitor*/) override
    {
        ++visits;
        return RootWalk::Continue;
    }

    uint64_t visits = 0; ///< How many times it was visited.
};

/// An exception space that counts every call made to it.
class CountingExceptionSpace final: public IExceptionSpace
{
  public:
    [[nodiscard]] ExceptionReach reach(uint32_t /*address*/) noexcept override
    {
        ++calls;
        return ExceptionReach::First;
    }

    [[nodiscard]] RootWalk reachEscaped(RootVisitor& /*visitor*/) override
    {
        ++calls;
        return RootWalk::Continue;
    }
    [[nodiscard]] RootWalk visitPayload(uint32_t /*address*/, RootVisitor& /*visitor*/) override
    {
        ++calls;
        return RootWalk::Continue;
    }
    void reclaimUnreached() noexcept override { ++calls; }

    uint64_t calls = 0; ///< How many calls were made to it.
};

/// A poll that counts its calls and never stops a collection.
class CountingPoll final: public ICollectionPoll
{
  public:
    [[nodiscard]] std::expected<void, CollectionStop> poll() override
    {
        ++calls;
        return {};
    }

    uint64_t calls = 0; ///< How many polls ran.
};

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

/// The layouts of a heap whose objects no test reads.
class NoLayouts final: public IObjectLayouts
{
  public:
    [[nodiscard]] ObjectLayout const& layoutOf(uint32_t /*typeId*/) const noexcept override
    {
        return _layout;
    }

  private:
    ObjectLayout _layout;
};

} // namespace

TEST_CASE("NullCollector.neverReclaims")
{
    auto memory = HostHeapMemory {};
    auto heap = Heap { memory, 4 * MinimumHalfBytes };
    REQUIRE(heap.grow(48));
    auto objects = std::vector<HeapOffset> {};
    for (auto const index: { 1U, 2U, 3U })
    {
        auto const offset = *heap.tryBump(16);
        std::memset(heap.at(offset), static_cast<int>(index), 16);
        objects.push_back(offset);
    }
    auto const used = heap.usedBytes();
    auto sources = std::array<CountingSource, 4> {};
    auto exceptions = CountingExceptionSpace {};
    auto poll = CountingPoll {};
    auto const layouts = NoLayouts {};
    auto context = CollectionContext {
        .heap = heap,
        .layouts = layouts,
        .exceptions = exceptions,
        .roots =
            RootSources {
                .store = sources[0], .registrations = sources[1], .host = sources[2], .pending = sources[3] },
        .poll = poll,
    };
    auto const collector = makeNullCollector();
    CHECK(collector->traits() == expectedTraits(CollectorKind::None));

    // Whatever the cause, nothing is visited, moved or reclaimed, and nothing is left paused.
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
        CHECK(collector->resume(context, mode).has_value());

    CHECK(heap.phase() == HeapPhase::Allocating);
    CHECK(heap.usedBytes() == used);
    for (auto const index: { 0U, 1U, 2U })
    {
        auto const* const bytes = heap.at(objects.at(index));
        for (auto const byte: std::span(bytes, 16))
            CHECK(std::to_integer<unsigned>(byte) == index + 1);
    }
    for (auto const& source: sources)
        CHECK(source.visits == 0);
    CHECK(exceptions.calls == 0);
    CHECK(poll.calls == 0);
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
    trigger.recordAllocation(1);
    CHECK(trigger.isDue());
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
