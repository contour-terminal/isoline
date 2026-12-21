// SPDX-License-Identifier: Apache-2.0
#include <isoline/garbagecollection/CopyingCollector.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <ranges>
#include <span>
#include <tuple>

#include <isoline/garbagecollection/StorageTypes.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::garbagecollection
{

namespace
{
    /// A poll that never stops a collection: what a host accessor's resume polls through (PollMode::None).
    class NeverStops final: public ICollectionPoll
    {
      public:
        [[nodiscard]] std::expected<void, CollectionStop> poll() override { return {}; }
    };

    [[nodiscard]] uint32_t loadWord(std::byte const* at) noexcept
    {
        auto word = uint32_t { 0 };
        std::memcpy(&word, at, sizeof(word));
        return word;
    }

    void storeWord(std::byte* at, uint32_t word) noexcept
    {
        std::memcpy(at, &word, sizeof(word));
    }

    /// The first index of the elements, each @p width wide from @p first, whose offset is at least @p byte.
    [[nodiscard]] uint64_t firstElementFrom(uint64_t byte, uint64_t first, uint64_t width) noexcept
    {
        return byte <= first ? 0 : (byte - first + width - 1) / width;
    }

    /// The bytes copyObjectBytes() copies inline, without a call to memcpy: a granule's.
    inline constexpr uint64_t InlineCopyBytes = CollectionGranuleBytes;

    /// Copies @p bytes, a multiple of ObjectAlignment, from @p from to @p to. A copy of at most a granule,
    /// as an object's header or a small struct's fields are, is two overlapping fixed-size copies that
    /// compile to a few loads and stores; a larger one calls memcpy.
    void copyObjectBytes(std::byte* to, std::byte const* from, uint64_t bytes) noexcept
    {
        static_assert(ObjectAlignment == 8 && InlineCopyBytes == 64);
        auto const copyEnds = [&]<std::size_t Half>() {
            std::memcpy(to, from, Half);
            std::memcpy(to + bytes - Half, from + bytes - Half, Half);
        };
        // The smallest first: a header's 8 bytes, a small struct's fields; a struct without fields has none.
        if (bytes == 8)
            std::memcpy(to, from, 8);
        else if (bytes == 16)
            std::memcpy(to, from, 16);
        else if (bytes == 0)
            return;
        else if (bytes <= 32)
            copyEnds.template operator()<16>();
        else if (bytes <= InlineCopyBytes)
            copyEnds.template operator()<32>();
        else
            std::memcpy(to, from, static_cast<std::size_t>(bytes));
    }

    /// Fills @p region with FromSpacePoison, so that a stale offset into it reads a pattern no object holds.
    void poison(std::span<std::byte> region) noexcept
    {
        for (auto const word: std::views::iota(std::size_t { 0 }, region.size() / sizeof(FromSpacePoison)))
            storeWord(region.data() + (word * sizeof(FromSpacePoison)), FromSpacePoison);
    }
} // namespace

/// The collector's side of a slice's visitors: copies what they forward, and queues the exceptions they
/// reach for the first time.
class CopyingCollector::Tracer final: public IRootTracer
{
  public:
    Tracer(CopyingCollector& collector, CollectionContext& context) noexcept:
        _collector { &collector }, _context { &context }
    {
    }

    [[nodiscard]] HeapOffset forward(HeapOffset offset) noexcept override
    {
        auto& heap = _context->heap.get();
        auto* const from = heap.at(offset);
        if (auto const forwarded = loadWord(from + ObjectForwardingOffset); forwarded != 0)
            return forwarded;
        auto const& layout = layoutOf(loadWord(from + ObjectTypeIdOffset));
        // To-space is as large as from-space's region, and each object is copied once: it always has room.
        auto const to = heap.tryBump(objectBytes(layout, from));
        ISOLINE_INVARIANT(to.has_value());
        // Only the header is copied now, so that forwarding costs the same whatever the object's size: the
        // scan copies each granule just before it traces it (scanObject()). Until then the copy's forwarding
        // word names its original, and no one reads the copy but the scan: the mutator runs only once the
        // collection completed (D7).
        auto* const copy = heap.at(*to);
        copyObjectBytes(copy, from, layout.headerBytes);
        storeWord(copy + ObjectForwardingOffset, offset);
        storeWord(from + ObjectForwardingOffset, *to);
        return *to;
    }

    /// The layout of the objects of @p typeId, through a one-entry cache: the objects a collection copies
    /// one after another are mostly of one type, and the scan reads the layout its forward() just read.
    /// @param typeId The type's TypeId, from an object's header.
    /// @return Its layout, which lives as long as the store.
    [[nodiscard]] ObjectLayout const& layoutOf(uint32_t typeId) noexcept
    {
        if (_cachedLayout == nullptr || typeId != _cachedTypeId)
        {
            _cachedLayout = &_context->layouts.get().layoutOf(typeId);
            _cachedTypeId = typeId;
        }
        return *_cachedLayout;
    }

    void reachException(uint32_t address) override
    {
        if (_context->exceptions.get().reach(address) == ExceptionReach::First)
            _collector->_exceptions.push_back(address);
    }

  private:
    CopyingCollector* _collector;
    CollectionContext* _context;
    ObjectLayout const* _cachedLayout = nullptr; ///< The layout layoutOf() last looked up; none yet.
    uint32_t _cachedTypeId = 0;                  ///< The TypeId it is the layout of.
};

CollectorTraits CopyingCollector::traits() const noexcept
{
    return { .moves = MovesObjects::Yes,
             .barrier = BarrierKind::None,
             .schedule = CollectionSchedule::Trigger };
}

std::expected<void, CollectionStop> CopyingCollector::collect(CollectionCause /*cause*/,
                                                              CollectionContext& context)
{
    Require(_phase == CollectionPhase::Idle);
    auto& heap = context.heap.get();
    auto const lead = leadFor(heap, context.pendingBytes);
    auto const fromExtent = heap.gapBytes() + heap.usedBytes();
    // The worklist's room for every exception the collection may reach, so that its walk allocates nothing:
    // it may run deep in the Throw stub's reserve. The arena's slots stay as they are until it completes, as
    // the mutator runs only once it has (D7). First, as a refusal (bad_alloc) then changes nothing.
    _exceptions.reserve(context.exceptions.get().slotCount());
    // Reserved before anything moves: a refusal leaves every root and every object as it was (D4).
    if (!heap.beginCollection(heap.bound()))
        return std::unexpected { CollectionStop::ReservationRefused };
    _retiredExtent = fromExtent;
    if (lead != 0)
    {
        poison(std::span(heap.at(heap.activeHalfStart()), static_cast<std::size_t>(lead)));
        heap.leaveGap(lead);
    }
    _roots = RootCursor {};
    _scan = ScanCursor { .object = heap.bumpOffset(), .granule = 0 };
    return runSlice(context, PollMode::Polls);
}

std::expected<void, CollectionStop> CopyingCollector::resumeCollection(CollectionContext& context,
                                                                       PollMode mode)
{
    if (_phase == CollectionPhase::Idle)
        return {};
    // A slice continues where the one before stopped, so nothing the mutator does may come between (D7's
    // resume-first rule). Its allocations are what the collector can see of it: to-space must be as it was.
    // The frames of a trapped call do unwind between slices, but they only drop roots, from the end of their
    // category, which leaves every cursor where it was.
    Require(context.heap.get().usedBytes() == _pausedUsedBytes);
    return runSlice(context, mode);
}

uint64_t CopyingCollector::leadFor(Heap const& heap, uint64_t pendingBytes) const noexcept
{
    if (_fromSpace != FromSpace::Poison)
        return 0;
    // To-space must still hold every survivor, as many bytes as from-space's objects at most; and the gap
    // must cost the allocation that collects no room a plain run gives it, the half grown to its limit: a
    // stress run fails no allocation a plain one passes. Each term is at most a half's limit, so the sum
    // cannot wrap.
    auto const survivors = heap.usedBytes();
    auto const fits =
        _retiredExtent + survivors <= heap.bound()
        && _retiredExtent + survivors + std::min(pendingBytes, MaxHeapBytes) <= heap.halfLimit();
    return fits ? _retiredExtent : 0;
}

std::expected<void, CollectionStop> CopyingCollector::runSlice(CollectionContext& context, PollMode mode)
{
    auto never = NeverStops {};
    auto pacer = CollectionPacer { mode == PollMode::Polls ? context.poll.get() : never };
    auto tracer = Tracer { *this, context };
    // A stopping pacer always holds its stop; Interrupted only names the impossible otherwise.
    auto const pause = [&](CollectionPhase phase) -> std::expected<void, CollectionStop> {
        _phase = phase;
        _pausedUsedBytes = context.heap.get().usedBytes();
        return std::unexpected { pacer.stop().value_or(CollectionStop::Interrupted) };
    };

    // Each stage continues from its cursor; the stages before it are done, every root they reached forwarded.
    if ((_phase == CollectionPhase::Idle || _phase == CollectionPhase::PausedInRoots)
        && walkRoots(context, tracer, pacer) == RootWalk::Stop)
        return pause(CollectionPhase::PausedInRoots);
    if (_phase == CollectionPhase::PausedInPayload && visitPayload(context, tracer, pacer) == RootWalk::Stop)
        return pause(CollectionPhase::PausedInPayload);
    if (auto const stopped = drain(context, tracer, pacer); stopped != CollectionPhase::Idle)
        return pause(stopped);
    finish(context);
    return {};
}

RootWalk CopyingCollector::walkRoots(CollectionContext& context, Tracer& tracer, CollectionPacer& pacer)
{
    for (auto const& row: RootOrderTable | std::views::drop(std::to_underlying(_roots.category)))
    {
        _roots.category = row.category;
        auto visitor = RootVisitor { context.heap.get(), tracer, pacer, _roots.visited };
        // The escaped exceptions are the store's (RootCategory::Store), so they come first.
        auto walk = row.category == RootCategory::Store ? context.exceptions.get().reachEscaped(visitor)
                                                        : RootWalk::Continue;
        if (walk == RootWalk::Continue)
            walk = (context.roots.*row.source).get().visitRoots(visitor);
        if (walk == RootWalk::Stop)
        {
            _roots.visited = visitor.logicalRoots();
            return RootWalk::Stop;
        }
        _roots.visited = 0;
    }
    return RootWalk::Continue;
}

RootWalk CopyingCollector::visitPayload(CollectionContext& context, Tracer& tracer, CollectionPacer& pacer)
{
    auto visitor = RootVisitor { context.heap.get(), tracer, pacer, _payloadVisited };
    if (context.exceptions.get().visitPayload(_exceptions[_nextException], visitor) == RootWalk::Stop)
    {
        _payloadVisited = visitor.logicalRoots();
        return RootWalk::Stop;
    }
    _payloadVisited = 0;
    ++_nextException;
    return RootWalk::Continue;
}

CollectionPhase CopyingCollector::drain(CollectionContext& context, Tracer& tracer, CollectionPacer& pacer)
{
    auto& heap = context.heap.get();
    // Breadth-first: every copy is scanned before the next payload copies more.
    do
    {
        while (_scan.object < heap.bumpOffset())
        {
            if (scanObject(context, tracer, pacer) == RootWalk::Stop)
                return CollectionPhase::PausedInObjects;
        }
        if (_nextException == _exceptions.size())
            return CollectionPhase::Idle;
    } while (visitPayload(context, tracer, pacer) == RootWalk::Continue);
    return CollectionPhase::PausedInPayload;
}

RootWalk CopyingCollector::scanObject(CollectionContext& context, Tracer& tracer, CollectionPacer& pacer)
{
    auto& heap = context.heap.get();
    auto* const copy = heap.at(_scan.object);
    // The header was copied when the object was forwarded, and the forwarding word names the original.
    auto const& layout = tracer.layoutOf(loadWord(copy + ObjectTypeIdOffset));
    auto const bytes = objectBytes(layout, copy);
    if (layout.elementBytes != 0 || bytes > CollectionGranuleBytes || _scan.granule != 0)
        return scanGranules(context, tracer, pacer, layout, bytes);
    // A struct of one granule, as most are: scanGranules()' work for it, without its bookkeeping. Its one
    // unit is counted, or a stopping poll leaves it untouched, as scanGranules() would.
    if (!pacer.advance(1))
        return RootWalk::Stop;
    auto const header = uint64_t { layout.headerBytes };
    copyObjectBytes(copy + header, heap.at(loadWord(copy + ObjectForwardingOffset)) + header, bytes - header);
    for (auto const field: layout.referenceFieldOffsets)
        traceCellWith(heap, tracer, RootEncoding::ReferenceWord, copy + field);
    // The copy complete, its forwarding word is a to-space object's: 0.
    storeWord(copy + ObjectForwardingOffset, 0);
    _scan = ScanCursor { .object = _scan.object + static_cast<HeapOffset>(bytes), .granule = 0 };
    return RootWalk::Continue;
}

RootWalk CopyingCollector::scanGranules(CollectionContext& context,
                                        Tracer& tracer,
                                        CollectionPacer& pacer,
                                        ObjectLayout const& layout,
                                        uint64_t bytes)
{
    auto& heap = context.heap.get();
    auto* const copy = heap.at(_scan.object);
    auto const header = uint64_t { layout.headerBytes };
    auto const* const original = heap.at(loadWord(copy + ObjectForwardingOffset));
    auto const granules = (bytes + CollectionGranuleBytes - 1) / CollectionGranuleBytes;
    auto const traceField = [&](uint64_t offset) {
        traceCellWith(heap, tracer, RootEncoding::ReferenceWord, copy + offset);
    };
    while (_scan.granule < granules)
    {
        // The granules are counted together; those before a stopping poll are copied and scanned, the rest
        // left, so the work between two polls is bounded by granules, not by the object's size.
        auto const before = pacer.units();
        auto const advanced = pacer.advance(granules - _scan.granule);
        auto const begin = _scan.granule * CollectionGranuleBytes;
        _scan.granule += pacer.units() - before;
        auto const end = _scan.granule * CollectionGranuleBytes;
        // Each granule is copied just before it is traced, as it is in from-space then.
        auto const copiedFrom = std::max(begin, header);
        auto const copiedTo = std::min(end, bytes);
        if (copiedFrom < copiedTo)
            copyObjectBytes(copy + copiedFrom, original + copiedFrom, copiedTo - copiedFrom);
        if (layout.elementBytes == 0)
        {
            auto const& fields = layout.referenceFieldOffsets;
            for (auto const field:
                 std::ranges::subrange(std::ranges::lower_bound(fields, begin), fields.end())
                     | std::views::take_while([&](uint32_t offset) { return offset < end; }))
                traceField(field);
        }
        else if (layout.elementKind == StorageKind::Ref)
        {
            auto const length = uint64_t { loadWord(copy + ArrayLengthOffset) };
            auto const firstElement = firstElementFrom(begin, layout.fixedBytes, layout.elementBytes);
            auto const lastElement =
                std::min(length, firstElementFrom(end, layout.fixedBytes, layout.elementBytes));
            for (auto const element: std::views::iota(std::min(firstElement, lastElement), lastElement))
                traceField(layout.fixedBytes + (element * layout.elementBytes));
        }
        if (!advanced)
            return RootWalk::Stop;
    }
    // The copy complete, its forwarding word is a to-space object's: 0.
    storeWord(copy + ObjectForwardingOffset, 0);
    _scan = ScanCursor { .object = _scan.object + static_cast<HeapOffset>(bytes), .granule = 0 };
    return RootWalk::Continue;
}

void CopyingCollector::finish(CollectionContext& context)
{
    auto& heap = context.heap.get();
    if (_fromSpace == FromSpace::Poison)
        poison(heap.fromSpace());
    heap.finishCollection();
    context.exceptions.get().reclaimUnreached();
    _exceptions.clear();
    _nextException = 0;
    _payloadVisited = 0;
    _phase = CollectionPhase::Idle;
    // Survivors filling more than half of the half leave the next allocations little room: it doubles,
    // within the limit. A refused growth leaves the heap as it was, and the allocation that follows grows
    // or fails on its own.
    if (heap.usedBytes() > heap.bound() / 2 && heap.bound() < heap.halfLimit())
        std::ignore = heap.grow(0);
}

std::unique_ptr<ICollector> makeCopyingCollector(FromSpace fromSpace)
{
    return std::make_unique<CopyingCollector>(fromSpace);
}

} // namespace isoline::garbagecollection
