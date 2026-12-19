// SPDX-License-Identifier: Apache-2.0
#pragma once

// What is known of an integer value's bits without running it: how many of its lowest bits are 0, and an
// upper bound on its unsigned value. Read from the operations that define it, through KnownBitsTable's rules
// (a constant, a shift by a constant, a mask, a sum, an extension), no deeper than KnownBitsDepth
// definitions, so that its cost per question is bounded whatever the function: a value no rule describes, a
// block parameter, or one past the depth is unknown (no zero bits, every value possible).
//
// Its readers: ConstantFolding drops an atomic's alignment check whose effective address has its low bits
// known 0 ((i << 2) & 252 is a multiple of 4); x86-64's selector drops a br_table's guard where its index's
// bound stays within the table; arm64's selector forms a 32-bit memory's access end with one W add where the
// index's bound keeps the sum below 2^32. Every rule reads the operations and their constant operands alone,
// never a value the program computes, so a bound holds under misspeculation too.

#include <cstdint>
#include <span>

#include <isoline/compiler/intermediate/Function.hpp>

namespace isoline::compiler::intermediate
{

/// What is known of an integer value's bits.
struct KnownBits
{
    uint8_t trailingZeros = 0;          ///< How many of its lowest bits are known 0; its width when it is 0.
    uint64_t maximum = ~uint64_t { 0 }; ///< An upper bound on its unsigned value, at most its width's ones.
};

/// How many definitions knownBitsOf() follows from a value, the value's own included.
inline constexpr auto KnownBitsDepth = uint32_t { 6 };

/// What is known of the bits of integer value @p value (an I32 or an I64).
/// @param function The function.
/// @param definitions Per value, the instruction a block lists that defines it; Unnumbered for none.
/// @param value The value.
/// @return Its known bits; nothing known for a value no KnownBitsTable rule describes.
[[nodiscard]] KnownBits knownBitsOf(Function const& function,
                                    std::span<uint32_t const> definitions,
                                    ValueId value) noexcept;

} // namespace isoline::compiler::intermediate
