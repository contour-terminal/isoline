// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include <isoline/runtime/TypeId.hpp>

namespace isoline::runtime
{

/// The most bytes generated code may allocate inline past the bump pointer the store last published
/// (GcHeapView::limit): the store zeroes them ahead, so that the window bounds that work per publish, and a
/// window used up takes one allocation through the runtime, which publishes the next.
inline constexpr auto InlineAllocationWindowBytes = uint64_t { 64 } << 10;

/// The least window a publish zeroes ahead of the bump pointer (Store::publishHeapView()). A publish zeroes
/// twice the zeroed memory allocated since the last (inline, or by the runtime for an object generated code
/// could have placed inline), at least this and at most InlineAllocationWindowBytes: bytes zeroed ahead that
/// a runtime allocation then takes and writes in full (a long array.new's, an array.new_data's) are zeroed
/// for nothing, so the window grows only with the work that wants it.
/// The longest array.new whose elements generated code's inline fast path fills
/// (compiler::translation's reserveInline()): its loop stores one element an iteration, each through
/// checkArrayIndex, where the runtime's fills a granule at a time, so that a longer one costs more inline
/// than the runtime's call does. A runtime allocation of one up to it counts toward the inline window
/// (Store::WindowDemand), as one generated code could have placed.
inline constexpr auto InlineFillElements = uint32_t { 64 };

inline constexpr auto InlineAllocationMinimumWindowBytes = uint64_t { 1 } << 10;

/// One type's supertype display as generated code reads it (P20 Decision D11): where its ancestors lie, the
/// root of its chain first and the type itself last, and its depth. Store::displayEntries() holds one per
/// TypeId; the ancestors are the store's own display's (Store::display()), which never move, but the entries
/// themselves move when the store interns more types, so generated code reads them again after every call and
/// allocation, through GcHeapView::displays.
struct DisplayEntry
{
    TypeId const* ancestors = nullptr; ///< depth + 1 TypeIds: ancestors[d] is the ancestor at depth d.
    uint32_t depth = 0;                ///< Its declared supertypes: 0 for a type without one.
    uint32_t padding = 0;              ///< Named, so that nothing is laid here.
};
static_assert(std::is_standard_layout_v<DisplayEntry> && std::is_trivially_copyable_v<DisplayEntry>);
static_assert(sizeof(DisplayEntry) == 16, "generated code scales a TypeId by 16 to reach its entry");

/// The store's GC heap as generated code reads it (P20 Decisions D4, D11, D12): one per store, at a stable
/// address (Store::gcHeapView()), which ExecutionState::gcHeap points at. The store rewrites it whenever the
/// heap moves, flips its halves, grows or bumps, and whenever it interns types; generated code reads every
/// field again after every call and allocation, each a collection site (the safepoint-reload set).
struct GcHeapView
{
    /// The active half's first byte less its first offset: base + an object's offset is its first byte.
    std::byte* base = nullptr;
    /// The active half's first offset (garbagecollection::HeapHalfTable): 8, or 2^31 + 8.
    uint32_t activeHalfStart = 0;
    uint32_t padding = 0; ///< Named, so that nothing is laid here.
    /// The active half's region size: an offset lies in the heap when offset - activeHalfStart < bound (D12).
    uint64_t bound = 0;
    /// The offset the next allocation lands at: generated code's inline allocation advances it, and the store
    /// adopts what it advanced by whenever generated code settles its budget (PollGate::settle()).
    uint64_t bump = 0;
    /// The offset inline allocation may reach: bump when it may not allocate at all. Never past the active
    /// half's region, the bytes the collection trigger has left (D5), or InlineAllocationWindowBytes past
    /// bump; every byte from bump to it is zero, so that an object placed there needs only its header and its
    /// nonzero fields written.
    uint64_t limit = 0;
    /// Every interned type's display entry, by TypeId; moved by every intern.
    DisplayEntry const* displays = nullptr;
    /// A zero word: what a cast reads in place of an object's header for a reference that has none (an i31,
    /// a null, a host object), so that one sequence serves every kind without a branch.
    uint64_t zero = 0;
};
static_assert(std::is_standard_layout_v<GcHeapView> && std::is_trivially_copyable_v<GcHeapView>);

} // namespace isoline::runtime
