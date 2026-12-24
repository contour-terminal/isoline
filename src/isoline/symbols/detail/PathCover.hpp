// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/debug/CodeLocation.hpp>

namespace isoline::symbols::detail
{

/// Whether a piece of code begins a statement, or goes on with the one before it.
enum class StatementPart : uint8_t
{
    Continues,
    Begins,
};

/// Code to stop in: instructions that begin in a range of module offsets.
struct CodeToCover
{
    debug::OffsetRange range {}; ///< The range.
    /// Which code belongs together, counted from 0: a place in it serves all of it.
    uint32_t key = 0;
    /// Which run of the key's code it is in, counted from 0 over all keys, rising: code that nothing of
    /// another line interrupts.
    uint32_t run = 0;
    uint32_t column = 0;                        ///< The column it has, from 1; 0 if it is not known.
    StatementPart part = StatementPart::Begins; ///< Whether the statement begins here.
};

/// A place that code needs.
struct CoveringPlace
{
    uint32_t key = 0;    ///< The code's key.
    uint32_t offset = 0; ///< The module offset of the instruction to stop at.
};

/// Finds where to stop for code that a compiler may have written in several places.
///
/// **No way misses it.** Whatever way leads through the function, it runs no code of a key without passing
/// one of the key's places, before it or as it gets there. So the first instruction of a key's code is a
/// place, and each later one that can be reached without passing one already taken. WebAssembly's control is
/// structured, so one walk over the body tells it: only a block's end and an `else` join ways, and a loop is
/// entered at its head alone. Where the walk cannot be sure, it takes a place more: an exception may leave a
/// try_table anywhere. Code behind a block that nothing leaves is never reached; but the validator, and so
/// the debugger, takes it for reachable, and a key without other code has its place there.
///
/// **Each copy has one.** A run that has no place yet gets one at its beginning if it is a copy of a run with
/// a place. It is one if it does more than half of that run's work: the same instructions at the same
/// columns, those that only move values or control aside. Half is enough if the other run is a copy itself. A
/// line that is merely left and come back to within one run, such as `a = b` / `? c` / `: d;`, goes on with
/// other work, and repeats a single addition or store at most. And it is taken for one if a statement begins
/// in both at one column, or at one that is not known, and the run is in a loop that has no place yet. So a
/// loop that an optimiser unrolled, split or began outside of itself is stopped in as often as its line runs.
///
/// **Limits.** The head of a loop is not stopped in at every turn where its parts have columns of their own,
/// nor always where an optimiser wrote some turns of the loop before it. A line whose run has little work, or
/// whose later part repeats all of it, may be stopped in twice a run.
///
/// **Never where a block begins.** A branch back to a loop goes behind its `loop` instruction, so a place
/// there would be passed once however often the loop turns. The place is the next instruction, which every
/// way into the block comes to; only where that is other code is it the opening one.
///
/// Code before @p setUpEnd has its place at the first instruction from there on instead. Should the ways part
/// before that, it is where they do; a call there is not taken for one that may throw.
/// @param function The function, with its Function::instructionOffsets.
/// @param code The code, by rising offset, no range overlapping another.
/// @param setUpEnd The end of the function's prologue; 0 without one.
/// @param stepBudget How many instructions may be looked at; afterwards what is left.
/// @return The places, in no order; none for a key without code that can be reached.
/// Nothing
///         if @p stepBudget did not suffice.
[[nodiscard]] std::optional<std::vector<CoveringPlace>> placesOnEveryWay(binary::Function const& function,
                                                                         std::span<CodeToCover const> code,
                                                                         uint32_t setUpEnd,
                                                                         uint64_t& stepBudget);

} // namespace isoline::symbols::detail
