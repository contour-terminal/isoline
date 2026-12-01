// SPDX-License-Identifier: Apache-2.0
#pragma once

// Spill slots: one per spilled value, a slot reused once the value it held is no longer live. Lifetimes are
// taken in order of their start, and the slot that frees first is the top of a min-heap (interval
// partitioning: as few slots as the most lifetimes live at once, in O(n log n)), as P5 Decision "Register
// allocation" has it. First-fit packing, which scans the slots for a free one, is quadratic. A lifetime may
// name a partner, a value copied to or from it (an edge's argument and its parameter): it takes the
// partner's slot where that is free by its start, so that the copy between them, a move from one slot to
// another on every pass of a loop's back edge, vanishes.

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

/// The positions a spilled value's slot is in use: [start, end).
struct SlotLifetime
{
    uint32_t start = 0; ///< Its first position.
    uint32_t end = 0;   ///< One past its last.
    /// The index of the lifetime of a value it is copied to or from, whose slot it prefers; NoSlotPartner.
    uint32_t partner = NoSlotPartner;
};

/// Where each lifetime's value is spilled.
struct SlotPacking
{
    std::pmr::vector<uint32_t> slots; ///< Per lifetime, in the input's order, its slot's index.
    uint32_t slotCount = 0;           ///< How many slots there are.
    uint64_t steps = 0;               ///< The slot candidates looked at and the heap's comparisons: the work.
};

/// Packs @p lifetimes into as few slots as the most of them that overlap, deterministically: lifetimes are
/// taken by start, those with a partner (or named one) first, then by index, in the order a count gives
/// them. Each takes its partner's slot where the partner was taken before it and the slot is free by its
/// start; else the slot a partner taken before it kept for it; else a slot is reused from the first one to
/// free. A lifetime whose partner starts after it ends keeps its slot out of the heap for that partner, so
/// that no lifetime in between takes it. A slot taken out of turn leaves its entry in the heap behind, stale
/// and skipped once it comes up, so the work stays O(n log n).
/// @param lifetimes The spilled values' lifetimes, in any order.
/// @param poll The compile's cancellation: the count's work and each lifetime taken are counted on it.
/// @param memory What the result and the temporaries allocate from.
/// @return Each lifetime's slot, the slot count, and the work done (O(n log n)); or Cancelled.
[[nodiscard]] std::expected<SlotPacking, CompileError> packSpillSlots(std::span<SlotLifetime const> lifetimes,
                                                                      CancellationPoll& poll,
                                                                      std::pmr::memory_resource& memory);

} // namespace isoline::compiler::registerallocation
