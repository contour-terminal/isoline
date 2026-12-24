// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <vector>

#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/Roots.hpp>

namespace isoline::garbagecollection
{

/// Where a collection is: idle, or paused in one of its stages (D7).
enum class CollectionPhase : uint8_t
{
    Idle,            ///< No collection is under way.
    PausedInRoots,   ///< Paused while it walked the roots.
    PausedInObjects, ///< Paused while it scanned the objects it copied.
    PausedInPayload, ///< Paused while it visited the payload of an exception it reached.
};

/// The Cheney semispace collector, the default (D4): precise, compacting and deterministic.
///
/// A collection reserves to-space as large as from-space's region, so every survivor has room, and copies
/// first what the roots refer to, in root order (the escaped exceptions, then RootOrderTable's sources),
/// then breadth-first what the copies refer to; the payload of each exception it reaches is visited once
/// the scan caught up with the copies, in the order the exceptions were reached. Every visit counts a unit,
/// and every object scanned one per CollectionGranuleBytes of it, so a collection polls before every
/// CollectionPollItems units (D7); a poll that stops pauses it, its scan state kept here, and
/// resumeCollection() completes it.
///
/// Forwarding an object copies its header only; the scan copies each granule of it just before tracing it,
/// so the work between two polls is bounded by CollectionPollItems granules and as many headers, whatever the
/// objects' sizes.
///
/// A resumed slice continues where the one before stopped, from a fresh pacer: among the roots from its
/// cursor (the category, and the roots of it visited, which RootVisitor passes), in a payload from the values
/// of it visited, and in the objects from the scan's granule. Nothing is walked again, so each slice that
/// pauses again first does CollectionPollItems units of work no slice did before, and a collection
/// interrupted at every poll still completes. That holds because nothing the mutator does comes between two
/// slices (D7's resume-first rule), which resumeCollection() checks of the one trace of it the collector can
/// see, an allocation. A completed collection grows the heap by doubling, within its limit, when the
/// survivors fill more than half of to-space.
///
/// It is a store's, used by one thread at a time.
class CopyingCollector final: public ICollector
{
  public:
    /// A collector that does @p fromSpace with from-space once a collection completes.
    /// @param fromSpace Release in production; Poison under the stress collector, which also starts each
    ///                  to-space's survivors past every offset its half held before (FromSpace::Poison).
    explicit CopyingCollector(FromSpace fromSpace) noexcept: _fromSpace { fromSpace } {}

    [[nodiscard]] CollectorTraits traits() const noexcept override;

    /// Precondition (checked): no collection is paused: a heap access resumes it first (D7).
    [[nodiscard]] std::expected<void, CollectionStop> collect(CollectionCause cause,
                                                              CollectionContext& context) override;

    [[nodiscard]] bool isPaused() const noexcept override { return _phase != CollectionPhase::Idle; }

    /// Precondition (checked): the heap allocated nothing since the pause: the mutator did not run (D7).
    [[nodiscard]] std::expected<void, CollectionStop> resumeCollection(CollectionContext& context,
                                                                       PollMode mode) override;

  private:
    class Tracer;

    /// Where the root walk is: the category it walks, and the roots of it visited so far.
    struct RootCursor
    {
        RootCategory category = RootCategory::Store; ///< The category walked; those before it are done.
        uint64_t visited = 0; ///< Its logical roots visited (RootVisitor::logicalRoots()).
    };

    /// Where the scan is: the object it scans next, and the granule of it.
    struct ScanCursor
    {
        HeapOffset object = 0; ///< The to-space offset of the object scanned next.
        uint64_t granule = 0;  ///< Its next granule (CollectionGranuleBytes) not yet scanned.
    };

    /// The bytes to-space's survivors start past in a collection of @p heap: 0 in production; under Poison,
    /// what the half held when it was from-space last, so that no offset it held then names a survivor, or 0
    /// when to-space would have no room for every survivor past it, or the half, grown to its limit, none for
    /// the allocation that collects as well.
    /// @param heap The heap, before the collection begins.
    /// @param pendingBytes The bytes of the allocation that collects (CollectionContext::pendingBytes).
    [[nodiscard]] uint64_t leadFor(Heap const& heap, uint64_t pendingBytes) const noexcept;

    /// Runs one slice of the collection under way, from where the one before stopped, up to its end or a
    /// stopping poll.
    [[nodiscard]] std::expected<void, CollectionStop> runSlice(CollectionContext& context, PollMode mode);

    /// Walks the roots from the cursor, in RootOrderTable's order, the escaped exceptions first.
    /// @return Stop once a poll stopped it, the cursor where it stopped.
    [[nodiscard]] RootWalk walkRoots(CollectionContext& context, Tracer& tracer, CollectionPacer& pacer);

    /// Visits the payload of the next reached exception, from the values of it visited before.
    /// @return Stop once a poll stopped it, the values visited kept.
    [[nodiscard]] RootWalk visitPayload(CollectionContext& context, Tracer& tracer, CollectionPacer& pacer);

    /// Scans the copies and visits the reached exceptions' payloads until both are done, or a poll stops it.
    /// @return Idle once both are done; or the stage a poll stopped it in.
    [[nodiscard]] CollectionPhase drain(CollectionContext& context, Tracer& tracer, CollectionPacer& pacer);

    /// Copies and scans the object at the cursor from its next granule, counting each granule at @p pacer.
    [[nodiscard]] RootWalk scanObject(CollectionContext& context, Tracer& tracer, CollectionPacer& pacer);

    /// scanObject() for an object of any size, granule by granule: an array, a struct past one granule, or
    /// one whose scan a poll stopped.
    /// @param layout The object's layout.
    /// @param bytes The object's size (objectBytes()).
    [[nodiscard]] RootWalk scanGranules(CollectionContext& context,
                                        Tracer& tracer,
                                        CollectionPacer& pacer,
                                        ObjectLayout const& layout,
                                        uint64_t bytes);

    /// Ends the collection: from-space given back (poisoned first, if so made), the unreached exceptions
    /// reclaimed, and the heap grown if the survivors crowd it.
    void finish(CollectionContext& context);

    FromSpace _fromSpace;
    CollectionPhase _phase = CollectionPhase::Idle;
    RootCursor _roots {};
    ScanCursor _scan {};
    std::vector<uint32_t> _exceptions {}; ///< The exceptions reached, in order; payloads before
                                          ///< _nextException are visited.
    std::size_t _nextException = 0;       ///< The first reached exception whose payload is not yet visited.
    uint64_t _payloadVisited = 0;         ///< The values of _nextException's payload visited so far.
    uint64_t _pausedUsedBytes = 0;        ///< To-space's used bytes when the collection paused.
    uint64_t _retiredExtent = 0;          ///< The bytes the inactive half held when it was from-space last.
};

} // namespace isoline::garbagecollection
