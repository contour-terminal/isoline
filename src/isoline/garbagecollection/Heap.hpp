// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <utility>

#include <isoline/garbagecollection/HeapMemory.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>

namespace isoline::garbagecollection
{

/// The two semispaces of the heap's offset range, split by bit 31 (D4).
enum class HeapHalf : uint8_t
{
    A, ///< Offsets [8, 2^31).
    B, ///< Offsets [2^31 + 8, 2^32).
};

/// The last HeapHalf enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastHeapHalf = HeapHalf::B;

/// One row of HeapHalfTable: a semispace and where its offsets start.
struct HeapHalfRow
{
    HeapHalf half;    ///< The half; equal to the row's index.
    HeapOffset start; ///< Its first offset: its region's first byte. 0 and 2^31 name no object (D2).
};

/// Every half, one row each, in HeapHalf order.
inline constexpr auto HeapHalfTable = std::to_array<HeapHalfRow>({
    { .half = HeapHalf::A, .start = 8 },
    { .half = HeapHalf::B, .start = (HeapOffset { 1 } << 31) + 8 },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: HeapHalfTable)
            if (std::to_underlying(row.half) != index++)
                return false;
        return index == std::to_underlying(LastHeapHalf) + std::size_t { 1 };
    }(),
    "HeapHalfTable must hold one row per HeapHalf, at the index of its enumerator");

/// The bit of an offset that names its half (D4).
inline constexpr HeapOffset HalfBit = HeapOffset { 1 } << 31;

/// The most bytes one half's offsets reach: 2^31 - 8.
inline constexpr uint64_t HalfCapacityBytes = (uint64_t { 1 } << 31) - 8;

/// The most bytes a heap may reserve, both halves together: 2^32 - 16 (D10's maxGcHeapBytes cap).
inline constexpr uint64_t MaxHeapBytes = 2 * HalfCapacityBytes;

/// The smallest region a half grows to, so that the first allocations do not each move it.
inline constexpr uint64_t MinimumHalfBytes = uint64_t { 64 } << 10;

/// Whether a heap is between collections or in one.
enum class HeapPhase : uint8_t
{
    Allocating, ///< Between collections: one half holds every object, the other no region.
    Collecting, ///< In a collection: to-space is active and allocated into, from-space still readable.
};

/// The active half as an engine reads and writes objects through it: an object at offset o lies at
/// base + (o - start), within bound bytes (D12). Valid until the next safepoint, which may move the half to
/// another region (a growth) or flip it (a collection): an engine reads it again after every one.
struct HeapWindow
{
    std::byte* base = nullptr; ///< The active half's first byte; null while it has no region.
    HeapOffset start = 0;      ///< The active half's first offset (Heap::activeHalfStart()).
    uint64_t bound = 0;        ///< The active half's region size (Heap::bound()).
};

/// The store's GC heap: two semispaces sharing one u32 offset range, each backed by a region of its current
/// size from an IHeapMemory, with a bump pointer into the active one (D4).
///
/// Between collections objects lie in the active half; a collection reserves the other half's region
/// (beginCollection()), allocates the survivors into it and gives the first back (finishCollection()). Every
/// region reserved at any instant, both halves and a half's next larger region together, stays within
/// maxBytes, so the active half never holds more than half of it: a collection then always has room for a
/// to-space as large as its from-space.
///
/// A heap is used by one thread at a time, as its store is.
class Heap
{
  public:
    /// An empty heap that reserves from @p memory at most @p maxBytes at once.
    ///
    /// Precondition (checked): @p maxBytes is at most MaxHeapBytes.
    /// @param memory Where its regions come from; it outlives the heap.
    /// @param maxBytes The bound of the bytes reserved at any instant, both halves included (D4).
    Heap(IHeapMemory& memory, uint64_t maxBytes) noexcept;

    /// Gives every region back.
    ~Heap();

    Heap(Heap const&) = delete;
    Heap(Heap&&) = delete;
    Heap& operator=(Heap const&) = delete;
    Heap& operator=(Heap&&) = delete;

    /// Allocates @p bytes in the active half: the fast path, a bump of its pointer.
    ///
    /// Precondition (checked): @p bytes is a multiple of ObjectAlignment, and at least an object's header.
    /// @param bytes The object's size (arrayBytes(), or a struct layout's fixedBytes), in u64 so that no
    ///              array's size is truncated on its way here.
    /// @return Its offset; or nothing when the active region has no room for it, as when @p bytes exceeds a
    ///         half's capacity: the slow path then grows the heap or collects.
    [[nodiscard]] std::optional<HeapOffset> tryBump(uint64_t bytes) noexcept
    {
        Require(bytes >= ObjectHeaderBytes && bytes % ObjectAlignment == 0);
        if (bytes > bound() - _used)
            return std::nullopt;
        // _used + bytes is at most bound(), itself at most HalfCapacityBytes: the offset stays in its half.
        auto const offset = activeHalfStart() + static_cast<HeapOffset>(_used);
        _used += bytes;
        return offset;
    }

    /// Takes the active half's bump pointer to @p bump: the objects generated code placed inline past it
    /// (runtime::GcHeapView), adopted as tryBump()'s would be.
    ///
    /// Precondition (checked): the heap is Allocating, and @p bump is ObjectAlignment-aligned, at or past
    /// bumpOffset() and within the active half's region.
    /// @param bump The offset the next allocation lands at.
    void adoptBump(HeapOffset bump) noexcept;

    /// Moves the active half to a region with room for @p bytes more, keeping every offset: the used bytes
    /// are copied, the old region given back, and base() changes. The region doubles, to at least
    /// MinimumHalfBytes and at least what @p bytes needs, and at most half of maxBytes.
    ///
    /// Precondition (checked): the heap is Allocating.
    /// @param bytes The bytes the next allocation needs.
    /// @return Nothing; or, the heap unchanged, Limit when the half would exceed half of maxBytes, or the
    ///         memory's refusal.
    [[nodiscard]] std::expected<void, AllocationFailure> grow(uint64_t bytes);

    /// Starts a collection: reserves @p bytes for the other half and makes it the active one, to-space, with
    /// nothing allocated in it; from-space stays readable through at().
    ///
    /// Precondition (checked): the heap is Allocating.
    /// @param bytes To-space's size, rounded up to ObjectAlignment.
    /// @return Nothing; or, the heap unchanged and nothing moved, Limit when to-space would exceed half of
    ///         maxBytes, or the memory's refusal.
    [[nodiscard]] std::expected<void, AllocationFailure> beginCollection(uint64_t bytes);

    /// Ends a collection: gives from-space's region back. The heap is Allocating again, in to-space.
    ///
    /// Precondition (checked): the heap is Collecting.
    void finishCollection() noexcept;

    /// Leaves the first @p bytes of to-space to no object, so that the survivors start past them: what a
    /// stress collection does (FromSpace::Poison). They count in no usedBytes(), and allocations land past
    /// them.
    ///
    /// Precondition (checked): the heap is Collecting, nothing allocated in to-space yet, and @p bytes a
    /// multiple of ObjectAlignment within bound().
    /// @param bytes The gap.
    void leaveGap(uint64_t bytes) noexcept;

    /// The active half's first byte: the byte of activeHalfStart().
    [[nodiscard]] std::byte* base() noexcept { return _regions[std::to_underlying(_active)].data(); }

    /// The active half as an engine reads objects through it: kept as the active half changes, since every
    /// invocation of the interpreter reads it on entry, so that reading it is a copy.
    [[nodiscard]] HeapWindow window() const noexcept { return _window; }
    /// The active half's region size: an offset is in it when offset - activeHalfStart() < bound() (D12).
    [[nodiscard]] uint64_t bound() const noexcept { return _regions[std::to_underlying(_active)].size(); }

    /// The active half.
    [[nodiscard]] HeapHalf activeHalf() const noexcept { return _active; }

    /// The active half's first offset: 8 or 2^31 + 8 (D4).
    [[nodiscard]] HeapOffset activeHalfStart() const noexcept
    {
        return HeapHalfTable[std::to_underlying(_active)].start;
    }

    /// Whether @p offset lies in the active half, to-space while Collecting: one compare of its half bit.
    [[nodiscard]] bool isInToSpace(HeapOffset offset) const noexcept
    {
        return ((offset ^ activeHalfStart()) & HalfBit) == 0;
    }

    /// From-space's region: the half a collection copies out of, given back when it finishes.
    ///
    /// Precondition (checked): the heap is Collecting.
    [[nodiscard]] std::span<std::byte> fromSpace() noexcept;

    /// The byte of @p offset, in either half.
    ///
    /// Precondition (checked): @p offset lies in a region its half holds.
    [[nodiscard]] std::byte* at(HeapOffset offset) noexcept { return locate(offset); }

    /// The byte of @p offset, in either half, read only.
    ///
    /// Precondition (checked): @p offset lies in a region its half holds.
    [[nodiscard]] std::byte const* at(HeapOffset offset) const noexcept { return locate(offset); }

    /// Whether the heap is between collections or in one.
    [[nodiscard]] HeapPhase phase() const noexcept { return _phase; }

    /// The bytes allocated in the active half, its gap (leaveGap()) left out.
    [[nodiscard]] uint64_t usedBytes() const noexcept { return _used - _gap; }

    /// The bytes at the active half's start that hold no object (leaveGap()).
    [[nodiscard]] uint64_t gapBytes() const noexcept { return _gap; }

    /// The offset the active half's next allocation lands at: past its gap and every object in it.
    [[nodiscard]] HeapOffset bumpOffset() const noexcept
    {
        return activeHalfStart() + static_cast<HeapOffset>(_used);
    }

    /// The bytes reserved from the memory now, both halves included: what maxGcHeapBytes charges (D4).
    [[nodiscard]] uint64_t reservedBytes() const noexcept { return _regions[0].size() + _regions[1].size(); }

    /// The bound of reservedBytes().
    [[nodiscard]] uint64_t maxBytes() const noexcept { return _maxBytes; }

    /// The most bytes the active half may grow to: half of maxBytes, rounded down to ObjectAlignment.
    [[nodiscard]] uint64_t halfLimit() const noexcept;

  private:
    /// Makes _window the active half's again, after the active half or its region changed.
    void refreshWindow() noexcept
    {
        _window = HeapWindow { .base = base(), .start = activeHalfStart(), .bound = bound() };
    }

    /// The region @p bytes rounded up to ObjectAlignment, reserved for a half, or why not.
    [[nodiscard]] std::expected<std::span<std::byte>, AllocationFailure> reserveHalf(uint64_t bytes);

    IHeapMemory* _memory;
    uint64_t _maxBytes;
    /// The byte of @p offset, at(): the regions' bytes are the heap's whatever its constness. Inline, as a
    /// collection locates every object it copies and every field it scans.
    [[nodiscard]] std::byte* locate(HeapOffset offset) const noexcept
    {
        auto const half = (offset & HalfBit) == 0 ? HeapHalf::A : HeapHalf::B;
        auto const& region = _regions[std::to_underlying(half)];
        auto const start = HeapHalfTable[std::to_underlying(half)].start;
        Require(offset >= start && offset - start < region.size());
        return region.data() + (offset - start);
    }

    std::array<std::span<std::byte>, 2> _regions {}; ///< Each half's region, by HeapHalf; empty when none.
    HeapHalf _active = HeapHalf::A;
    HeapPhase _phase = HeapPhase::Allocating;
    uint64_t _used = 0; ///< The active half's bump pointer, from its start.
    uint64_t _gap = 0;  ///< The bytes at the active half's start that hold no object.
    /// The active half's base, start and bound (window()), as refreshWindow() last read them.
    HeapWindow _window { .base = nullptr,
                         .start = HeapHalfTable[std::to_underlying(HeapHalf::A)].start,
                         .bound = 0 };
};

} // namespace isoline::garbagecollection
