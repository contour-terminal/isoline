// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string_view>

#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/meta/EnumRows.hpp>

namespace isoline::garbagecollection
{

/// Why a collection runs.
enum class CollectionCause : uint8_t
{
    HeapFull,           ///< An allocation found no room the heap could grow to.
    ExceptionArenaFull, ///< An exception found the arena full (D8).
    HostRequest,        ///< The host asked for one (api::Store::collect()).
    Stress,             ///< The stress collector collects at every safepoint.
    Resume,             ///< A heap access completes a paused collection (D7).
};

/// Whether a completed collection restarts the trigger's count (D5).
enum class TriggerReset : uint8_t
{
    Keeps,  ///< It leaves the count alone: a stress or a host collection, so that stress runs reach the same
            ///< real collections as plain runs.
    Resets, ///< It restarts the count: a real collection, the one the trigger or a full arena asked for.
};

/// One row of CollectionCauseTable: a cause, how it reads, and whether its collection resets the trigger.
struct CollectionCauseRow
{
    CollectionCause cause; ///< The cause; equal to the row's index.
    std::string_view name; ///< How it reads.
    TriggerReset trigger;  ///< Whether a collection of it restarts the trigger's count.
};

/// The last CollectionCause enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastCollectionCause = CollectionCause::Resume;

/// Every cause, one row each, in CollectionCause order. Resume keeps the count: whoever resumes a paused
/// collection knows its first cause, and resets the count by that cause's row when it completes.
inline constexpr auto CollectionCauseTable = std::to_array<CollectionCauseRow>({
    { .cause = CollectionCause::HeapFull, .name = "heap full", .trigger = TriggerReset::Resets },
    { .cause = CollectionCause::ExceptionArenaFull,
      .name = "exception arena full",
      .trigger = TriggerReset::Resets },
    { .cause = CollectionCause::HostRequest, .name = "host request", .trigger = TriggerReset::Keeps },
    { .cause = CollectionCause::Stress, .name = "stress", .trigger = TriggerReset::Keeps },
    { .cause = CollectionCause::Resume, .name = "resume", .trigger = TriggerReset::Keeps },
});

static_assert(meta::firstMisplacedRow<LastCollectionCause>(CollectionCauseTable, &CollectionCauseRow::cause)
                  == meta::NoMisplacedRow,
              "CollectionCauseTable must hold one row per CollectionCause, at the index of its enumerator");

/// The fewest bytes a store allocates between two real collections (D5): its CollectionTrigger's minimum, so
/// that a heap of few live bytes is not collected at every small growth.
inline constexpr uint64_t GcTriggerMinimumBytes = uint64_t { 1 } << 20;

/// When a real collection is due (D5): once the bytes allocated since the last real collection reach
/// max(minimumBytes, the bytes live after it). Only a collection whose cause resets the trigger
/// (CollectionCauseTable) restarts the count, so a stress collection at every safepoint leaves it as a plain
/// run has it. It is a store's, used by one thread at a time.
class CollectionTrigger
{
  public:
    /// A trigger due after @p minimumBytes allocated, at the least.
    /// @param minimumBytes The fewest bytes allocated between two real collections.
    explicit CollectionTrigger(uint64_t minimumBytes) noexcept:
        _minimumBytes { minimumBytes }, _thresholdBytes { minimumBytes }
    {
    }

    /// Counts an allocation of @p bytes.
    void recordAllocation(uint64_t bytes) noexcept { _allocatedBytes += bytes; }

    /// Whether a real collection is due.
    [[nodiscard]] bool isDue() const noexcept { return _allocatedBytes >= _thresholdBytes; }

    /// Records a completed collection of @p cause, which left @p liveBytes live: one whose cause resets the
    /// trigger restarts the count, due again after max(minimumBytes, @p liveBytes); any other changes
    /// nothing.
    /// @param cause Why it ran.
    /// @param liveBytes The bytes live after it.
    void recordCollection(CollectionCause cause, uint64_t liveBytes) noexcept
    {
        if (CollectionCauseTable[std::to_underlying(cause)].trigger == TriggerReset::Keeps)
            return;
        _allocatedBytes = 0;
        _thresholdBytes = std::max(_minimumBytes, liveBytes);
    }

    /// The bytes allocated since the last real collection.
    [[nodiscard]] uint64_t allocatedBytes() const noexcept { return _allocatedBytes; }

  private:
    uint64_t _minimumBytes;
    uint64_t _thresholdBytes;
    uint64_t _allocatedBytes = 0;
};

/// Whether a collector moves the objects it keeps.
enum class MovesObjects : uint8_t
{
    No,  ///< Objects stay where they were allocated.
    Yes, ///< Objects move: every root and field referring to one is rewritten.
};

/// The write barrier a collector needs at every reference store (D4).
enum class BarrierKind : uint8_t
{
    None,      ///< None: no store is recorded.
    Recording, ///< Test-only: records every reference store, so that tests see the hook fire at every site.
};

/// When a store asks a collector to collect (D5).
enum class CollectionSchedule : uint8_t
{
    Trigger,        ///< When the trigger is due, the heap is full, or the host asks (CollectionTrigger).
    EverySafepoint, ///< Test-only: also at every safepoint, with CollectionCause::Stress (StressCollector).
};

/// What engines must know of a collector.
struct CollectorTraits
{
    MovesObjects moves;  ///< Whether it moves objects.
    BarrierKind barrier; ///< The barrier it needs.
    /// When the store asks it to collect. It may change only within a collection, as a StressCollector's
    /// ends once its budget is spent; the store reads it again after each.
    CollectionSchedule schedule;

    [[nodiscard]] bool operator==(CollectorTraits const&) const = default;
};

/// Whether a collection resumed from outside guest code polls.
enum class PollMode : uint8_t
{
    None,  ///< It completes without polling: a host accessor, which has no trap channel (D7).
    Polls, ///< It polls as a collection does, and may pause again: a guest re-entry.
};

/// Whether a collection reached an exception before.
enum class ExceptionReach : uint8_t
{
    Again, ///< It was reached before in this collection: its payload is traced already.
    First, ///< It is reached for the first time in this collection: its payload is to be traced.
};

/// The exception arena as a collection sees it: a space whose exceptions never move (D8). A collection
/// reaches some of them (reach()), traces what their payloads refer to (visitPayload()), and reclaims the
/// rest (reclaimUnreached()).
class IExceptionSpace
{
  public:
    virtual ~IExceptionSpace();

    /// How many slots the arena has, live or free: the most exceptions a collection can reach, so that a
    /// collector reserves its worklist for them before it walks, deep in a stub's reserve as it may run
    /// (StackBounds.stubReserveCoversEveryStub), where no allocation should be.
    [[nodiscard]] virtual std::size_t slotCount() const noexcept = 0;

    /// Records that the collection reached the live exception at @p address.
    /// @param address The exception's store address.
    /// @return Whether it was reached before in this collection.
    [[nodiscard]] virtual ExceptionReach reach(uint32_t address) noexcept = 0;

    /// Visits every exception that is a root by itself: one that escaped to the host, each one logical root
    /// (RootVisitor::visitException()), so that they count toward the collection's polls. It is their only
    /// owner: no root source reports them (RootCategory::Store), so each is visited once a walk.
    /// @param visitor Receives each.
    /// @return Stop once the visitor stopped the walk, the rest unvisited.
    [[nodiscard]] virtual RootWalk reachEscaped(RootVisitor& visitor) = 0;

    /// Visits the payload of the live exception at @p address, each value a ValueCell root, rewritten in
    /// place when its object moves.
    /// @param address The exception's store address.
    /// @param visitor Receives the payload's values.
    /// @return Stop once the visitor stopped the walk (RootVisitor::visit()), the rest of the payload
    /// unvisited.
    [[nodiscard]] virtual RootWalk visitPayload(uint32_t address, RootVisitor& visitor) = 0;

    /// Reclaims every exception the collection did not reach, and forgets which it reached: the collection's
    /// end.
    virtual void reclaimUnreached() noexcept = 0;

    /// Forgets which exceptions the collection reached, reclaiming none: a collection abandoned before its
    /// end (the null collector's, stopped by a poll), so that the next one starts with none reached.
    virtual void forgetReached() noexcept = 0;
};

/// What one collection works on: the heap, the exception space, the root sources in their order and the poll.
struct CollectionContext
{
    std::reference_wrapper<Heap> heap;                    ///< The GC heap.
    std::reference_wrapper<IObjectLayouts const> layouts; ///< The layouts its objects' headers name.
    std::reference_wrapper<IExceptionSpace> exceptions;   ///< The exception arena, which never moves (D8).
    RootSources roots;                            ///< The root sources, visited in RootOrderTable's order.
    std::reference_wrapper<ICollectionPoll> poll; ///< How the collection polls (D7).
    /// The bytes of the allocation that collects, which must fit once it completes; 0 when no allocation
    /// does. Named at every construction, as every other field is: a context has no default.
    uint64_t pendingBytes;
};

/// A garbage collector: what reclaims the GC heap's unreachable objects and the arena's exceptions.
class ICollector
{
  public:
    virtual ~ICollector();

    /// What engines must know of it.
    [[nodiscard]] virtual CollectorTraits traits() const noexcept = 0;

    /// Collects.
    /// @param cause Why.
    /// @param context What it works on.
    /// @return Nothing once it completed; or why it stopped: paused (Interrupted, StepLimitExceeded), or
    ///         ReservationRefused with nothing moved.
    [[nodiscard]] virtual std::expected<void, CollectionStop> collect(CollectionCause cause,
                                                                      CollectionContext& context) = 0;

    /// Whether a collection is paused (D7): any heap access must resume it first.
    [[nodiscard]] virtual bool isPaused() const noexcept = 0;

    /// Resumes a paused collection, re-visiting every current root source; nothing when none is paused.
    /// @param context What it works on now.
    /// @param mode Whether it polls: a guest re-entry polls, a host accessor completes it.
    /// @return Nothing once it completed; or why it paused again (only when @p mode polls).
    [[nodiscard]] virtual std::expected<void, CollectionStop> resumeCollection(CollectionContext& context,
                                                                               PollMode mode) = 0;

    /// The write barrier (D4): told of a reference stored into the field or element at @p fieldOffset of the
    /// object at @p object. Every engine calls it at each reference store (struct.set, array.set, array.fill,
    /// array.copy, array.init_elem) when traits().barrier is not BarrierKind::None, through
    /// runtime::Store::recordReferenceStore(); a collector that needs no barrier does nothing, as this does.
    /// @param object The object's offset.
    /// @param fieldOffset The field's or element's offset from the object's start.
    virtual void recordStore(HeapOffset object, uint32_t fieldOffset);
};

/// A collector that never reclaims an object: Wasmtime's null collector's analogue, the benchmark floor, and
/// what short-lived stores choose. An allocation the heap has no room for fails. The exception arena is
/// reclaimed all the same, as P3's sweep did before the GC heap came: a guest that uses no GC throws and
/// catches without bound under it, as it did before (controller ruling, 2026-12-03).
///
/// Its collection marks without moving: the roots, then every object of the heap (none is reclaimed, so each
/// one's exnref fields are roots too), then the payload of each exception reached. It never pauses: a poll
/// that stops it abandons it, nothing reclaimed (IExceptionSpace::forgetReached()), as P3's sweep was.
/// @return A new one.
[[nodiscard]] std::unique_ptr<ICollector> makeNullCollector();

/// What a moving collector does with from-space once it copied the survivors out of it.
enum class FromSpace : uint8_t
{
    Release, ///< Gives it back to the heap's memory.
    Poison,  ///< Test-only: fills it with FromSpacePoison first, so that a stale offset reads a pattern no
             ///< object holds, and gives it back, so that under ASan a stale read aborts (StressCollector).
             ///< When the half is to-space again, two collections on, its survivors start past every offset
             ///< it held, behind poison, so that an offset held across both flips names no live object
             ///< either; unless to-space would then have no room for every survivor, or the half, grown to
             ///< its limit, none for the allocation that collects (CollectionContext::pendingBytes).
};

/// The word a poisoned from-space is filled with (FromSpace::Poison), in host byte order.
inline constexpr auto FromSpacePoison = uint32_t { 0xDEAD'BEEF };

/// The Cheney semispace collector (D4): precise, compacting and deterministic, copy order being root order
/// then breadth-first. It pauses at an interrupt and resumes at the next heap access (D7).
/// @param fromSpace What it does with from-space once a collection completes.
/// @return A new one.
[[nodiscard]] std::unique_ptr<ICollector> makeCopyingCollector(FromSpace fromSpace);

/// The collectors a store can be given.
enum class CollectorKind : uint8_t
{
    Copying, ///< The Cheney semispace collector, the default (D4).
    None,    ///< The null collector: never reclaims an object; exceptions it reclaims as P3 did.
};

/// The last CollectorKind enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastCollectorKind = CollectorKind::None;

/// One row of CollectorTable: a collector, its name and how one is built.
struct CollectorRow
{
    CollectorKind kind;                       ///< The collector; equal to the row's index.
    std::string_view name;                    ///< Its name.
    std::unique_ptr<ICollector> (*factory)(); ///< Builds one.
};

/// Every collector, one row each, in CollectorKind order.
inline constexpr auto CollectorTable = std::to_array<CollectorRow>({
    { .kind = CollectorKind::Copying,
      .name = "copying",
      .factory = [] { return makeCopyingCollector(FromSpace::Release); } },
    { .kind = CollectorKind::None, .name = "none", .factory = makeNullCollector },
});

static_assert(meta::firstMisplacedRow<LastCollectorKind>(CollectorTable, &CollectorRow::kind)
                  == meta::NoMisplacedRow,
              "CollectorTable must hold one row per CollectorKind, at the index of its enumerator");

} // namespace isoline::garbagecollection
