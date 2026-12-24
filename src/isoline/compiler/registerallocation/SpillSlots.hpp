// SPDX-License-Identifier: Apache-2.0
#pragma once

// Spill slots: one per spilled value, a slot reused once the value it held is no longer live. Lifetimes are
// taken in order of their start, and the slot that frees first is the top of a min-heap (interval
// partitioning: as few slots as the most lifetimes live at once, in O(n log n)), as P5 Decision "Register
// allocation" has it. First-fit packing, which scans the slots for a free one, is quadratic. A lifetime may
// name a partner, a value copied to or from it (an edge's argument and its parameter): it takes the
// partner's slot where that is free by its start, so that the copy between them, a move from one slot to
// another on every pass of a loop's back edge, vanishes.

#include <array>
#include <cstdint>
#include <expected>
#include <memory_resource>
#include <span>
#include <vector>

#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileError.hpp>

namespace isoline::compiler::registerallocation
{

/// No partner.
inline constexpr auto NoSlotPartner = UINT32_MAX;

/// How wide a spilled value's slot is: a word, or a v128's 16 bytes (P5b Decision D4). Slots of one size are
/// shared only among values of that size.
enum class SlotSize : uint8_t
{
    Bytes8,  ///< A scalar or a reference: one word.
    Bytes16, ///< A v128.
};

/// One SlotSize: its bytes. The rows are in the order the sizes are laid out in the spill area, the widest
/// first, so that every slot sits at a multiple of its own size from the area's base.
struct SlotSizeRow
{
    SlotSize size;  ///< The size.
    uint32_t bytes; ///< Its bytes.
};

/// Every SlotSize, widest first: the order of the spill area.
inline constexpr auto SlotSizeTable = std::to_array<SlotSizeRow>({
    { .size = SlotSize::Bytes16, .bytes = 16 },
    { .size = SlotSize::Bytes8, .bytes = 8 },
});

static_assert(SlotSizeTable.size() == 2 && SlotSizeTable[0].bytes > SlotSizeTable[1].bytes,
              "SlotSizeTable must hold every SlotSize once, widest first");

/// The positions a spilled value's slot is in use: [start, end).
struct SlotLifetime
{
    uint32_t start = 0; ///< Its first position.
    uint32_t end = 0;   ///< One past its last.
    /// The index of the lifetime of a value it is copied to or from, whose slot it prefers; NoSlotPartner.
    /// A partner of another size is none.
    uint32_t partner = NoSlotPartner;
    SlotSize size = SlotSize::Bytes8; ///< Its slot's width.
    /// Up to where its slot stays its own against every lifetime but its partner's: a loop header's parameter
    /// is written by the loop's back edges, at the loop's end, past its last use. Another value sharing the
    /// slot there, read or written by the same edge's moves, makes those moves a cycle through the scratch
    /// slot. 0 for none.
    uint32_t reservedUntil = 0;
    /// How often its slot is read or written, each access weighed by its loop depth. Of each size, the
    /// slots whose lifetimes weigh the most sit nearest the area's base, where a one-byte displacement
    /// still reaches them from the stack pointer; equal weights keep the packing's order.
    uint64_t weight = 0;
};

/// Where each lifetime's value is spilled.
struct SlotPacking
{
    std::pmr::vector<uint32_t> slots;   ///< Per lifetime, in the input's order, its slot's index.
    std::pmr::vector<uint32_t> offsets; ///< Per lifetime, in the input's order, its slot's byte offset.
    uint32_t slotCount = 0;             ///< How many slots there are.
    uint64_t bytes = 0;                 ///< The bytes they take together: the spill area's size.
    uint64_t steps = 0; ///< The slot candidates looked at and the heap's comparisons: the work.
};

/// Packs @p lifetimes into as few slots as the most of them that overlap, deterministically: lifetimes are
/// taken by start, those with a partner (or named one) first, then by index, in the order a count gives
/// them. Each takes its partner's slot where the partner was taken before it and the slot is free by its
/// start; else the slot a partner taken before it kept for it; else a slot is reused from the first one to
/// free. A lifetime whose partner starts after it ends keeps its slot out of the heap for that partner, so
/// that no lifetime in between takes it. A slot taken out of turn leaves its entry in the heap behind, stale
/// and skipped once it comes up, so the work stays O(n log n). Each SlotSize packs apart, in SlotSizeTable's
/// order: the 16-byte slots first, from offset 0, then the 8-byte ones, so no two slots overlap. Within
/// a size, the slots are numbered by the summed weight of their lifetimes, the heaviest first.
/// @param lifetimes The spilled values' lifetimes, in any order.
/// @param poll The compile's cancellation: the count's work and each lifetime taken are counted on it.
/// @param memory What the result and the temporaries allocate from.
/// @return Each lifetime's slot and its offset, the slot count, the area's bytes, and the work done
///         (O(n log n)); or Cancelled.
[[nodiscard]] std::expected<SlotPacking, CompileError> packSpillSlots(std::span<SlotLifetime const> lifetimes,
                                                                      CancellationPoll& poll,
                                                                      std::pmr::memory_resource& memory);

} // namespace isoline::compiler::registerallocation
