// SPDX-License-Identifier: Apache-2.0
#pragma once

// The stretches of a function that no memory motion interrupts: what a guard's proof is good for. A guard
// (checkMemory, inBoundsAddress, checkTable, loadTableRow, checkFunctionReference) returns a pointer into the
// store's current storage; an operation that may grow or move a memory or table (MemoryMotionTable,
// Guards.hpp) may leave that pointer dangling. So a pointer is used only in the stretch its guard ran in: the
// verifier refuses any other use (VerifierErrorCode::AddressAcrossMemoryMotion), and EliminateBoundsChecks
// takes a dominating check's proof only within its stretch. Both read this one numbering.
//
// Every program point is in one stretch: the entry's, one that starts right after each operation that may
// move memory, or one that starts at a block whose incoming edges arrive in different stretches. Two points
// share a stretch only when no path from the one to the other passes an operation that may move memory: a
// point of stretch s is dominated by where s starts, every path to it passed that start last with no motion
// since, and every point of s that dominates it lies after that start on each such path.

#include <cstdint>
#include <limits>
#include <memory_resource>
#include <vector>

#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Interruption.hpp>

namespace isoline::compiler::intermediate
{

/// A stretch: 0 is the entry's, 1 + i the one after the motion at instruction i, 1 + instructionCount() + b
/// the one that starts at block b's entry.
using Stretch = uint64_t;

/// The stretch of a point no path from the entry reaches.
inline constexpr auto UnreachedStretch = std::numeric_limits<Stretch>::max();

/// What ends a stretch: the operations a proof does not survive.
enum class StretchBoundary : uint8_t
{
    MemoryMotion, ///< Every operation that may grow or move a memory or table (MemoryMotionTable).
    /// Every operation at which a collection may run (CollectionSiteTable, P20b D5): the GC heap's base and
    /// the addresses derived from it are good within such a stretch only (HeapAddresses.hpp).
    Collection,
};

/// Whether @p operation ends a stretch of @p boundary.
[[nodiscard]] bool endsStretch(StretchBoundary boundary, Operation operation) noexcept;

/// The entry stretch of every block of a function. Under MemoryMotion, a forward walk from the entry that
/// changes each block's at most twice (unreached, one stretch, its own), so it visits each block at most
/// three times; a block one stretch reaches first and another later takes its own, even where its edges then
/// all arrive in one. Under Collection, rounds over reverse postorder until no exit changes, each block's
/// entry the meet of its predecessors' exits: a block every edge reaches in one stretch is in it (P20b: what
/// ShareHeapBases' heap bases need past merges no collection site reaches, and through loops); a block whose
/// entry changed more often than there are blocks takes its own for good, which bounds the rounds.
class MemoryStretches
{
  public:
    /// The stretches of @p function, whose control-flow graph is @p graph, a step of @p poll per instruction
    /// walked. Stopped by it, the walk ends where it is, its entries incomplete: the caller asks @p poll and
    /// discards them.
    /// @param function A function whose terminators are well-formed.
    /// @param graph Its control-flow graph; need not outlive this.
    /// @param poll What the walk asks whether to go on.
    /// @param memory What this allocates from.
    /// @param boundary What ends a stretch: memory motion by default, or a collection site.
    MemoryStretches(Function const& function,
                    ControlFlowGraph const& graph,
                    InterruptionPoll& poll,
                    std::pmr::memory_resource& memory,
                    StretchBoundary boundary = StretchBoundary::MemoryMotion);

    /// The stretch @p block's entry is in; UnreachedStretch when no path reaches it.
    [[nodiscard]] Stretch entryOf(BlockId block) const noexcept
    {
        return _entries[std::to_underlying(block)];
    }

    /// The stretch that starts after the instruction at @p index when it ends one of @p boundary (by default,
    /// when it may move memory); @p current otherwise. Walking a block's listed instructions from entryOf()
    /// with it gives each one's stretch.
    /// @param function The function.
    /// @param index An instruction it lists.
    /// @param current The stretch the instruction runs in.
    /// @param boundary What ends a stretch.
    [[nodiscard]] static Stretch after(Function const& function,
                                       uint32_t index,
                                       Stretch current,
                                       StretchBoundary boundary = StretchBoundary::MemoryMotion) noexcept;

  private:
    /// Collection's entries: rounds over reverse postorder (the class's comment).
    void collectionEntries(Function const& function,
                           ControlFlowGraph const& graph,
                           InterruptionPoll& poll,
                           std::pmr::memory_resource& memory);

    std::pmr::vector<Stretch> _entries;
};

} // namespace isoline::compiler::intermediate
