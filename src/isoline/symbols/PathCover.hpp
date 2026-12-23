// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/debug/CodeLocation.hpp>

namespace isoline::symbols
{

/// Code to stop in: instructions that begin in a range of module offsets.
struct CodeToCover
{
    debug::OffsetRange range {}; ///< The range.
    uint32_t key = 0; ///< Which code belongs together, counted from 0: a place in it serves all of it.
};

/// A place that code needs.
struct CoveringPlace
{
    uint32_t key = 0;    ///< The code's key.
    uint32_t offset = 0; ///< The module offset of the instruction to stop at.
};

/// Finds where to stop so that no way through a function runs the code of a key without passing one of the
/// key's places, before it or as it gets there.
///
/// The first instruction of a key's code is a place, and each later one that can be reached without passing
/// one already taken: so a loop's head stays one place though the loop comes back to it, and the copies of a
/// line in an unrolled loop and in what is left of it are two. WebAssembly's control is structured, so one
/// walk over the body tells it: only a block's end and an `else` join ways, and a loop is entered at its head
/// alone. Where the walk cannot be sure, it takes a place more: an exception may leave a try_table anywhere,
/// and code behind a block nothing leaves counts as reached, as it does for the validator.
///
/// Code before @p setUpEnd has its place at the first instruction from there on instead. Should the ways part
/// before that, it is where they do.
/// @param function The function, with its Function::instructionOffsets.
/// @param code The code, by rising offset, no range overlapping another.
/// @param setUpEnd The end of the function's prologue; 0 without one.
/// @param stepBudget How many instructions may be looked at; afterwards what is left.
/// @return The places, those of a key by rising offset; none for a key without code that can be reached.
/// Nothing
///         if @p stepBudget did not suffice.
[[nodiscard]] std::optional<std::vector<CoveringPlace>> placesOnEveryWay(binary::Function const& function,
                                                                         std::span<CodeToCover const> code,
                                                                         uint32_t setUpEnd,
                                                                         uint64_t& stepBudget);

} // namespace isoline::symbols
