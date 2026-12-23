// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Error.hpp>

namespace isoline::dwarf::detail
{

/// What is known about a number besides its bits.
enum class NumberKind : uint8_t
{
    /// Written in the expression, or computed from such numbers alone: all 64 bits are what the compiler
    /// meant, and it takes the width of what it meets.
    Literal,
    /// Read from the program, or an address: nobody says whether it has a sign.
    Plain,
    Unsigned, ///< Of a type without a sign.
    Signed,   ///< Of a type with one.
};

/// The bits of the widest number that is computed with.
inline constexpr auto MaxNumberWidth = uint8_t { 64 };

/// A number on the stack of an expression.
struct Number
{
    uint64_t bits = 0;                     ///< Its bits; those from width on are 0.
    uint8_t width = MaxNumberWidth;        ///< How many it has, 1 to MaxNumberWidth.
    NumberKind kind = NumberKind::Literal; ///< What else is known.
};

/// A number, or why there is none.
using NumberResult = std::expected<Number, ErrorCode>;

/// Makes a number.
/// @param bits Its bits, of which those from @p width on are dropped.
/// @param width How many it has.
/// @param kind What else is known.
/// @return The number.
[[nodiscard]] Number numberOf(uint64_t bits, uint8_t width, NumberKind kind) noexcept;

/// Computes with two numbers.
/// @param op An operator of OperatorKind::Unary, for which both are the same number, or of Binary.
/// @param left The number that was pushed first.
/// @param right The topmost number.
/// @param addressWidth The bits of an address: the width of two numbers that are both literal.
/// @return The result, of the width of the operands. BadForm if they have different widths or the result
///         depends on what is not known: whether they have a sign. LimitReached for a division by zero.
[[nodiscard]] NumberResult compute(Op op, Number const& left, Number const& right, uint8_t addressWidth);

/// Converts a number, as DW_OP_convert does between types of integers.
/// @param number The number.
/// @param width The bits of the new type.
/// @param kind Its sign: Plain for the type without a name, of the width of an address.
/// @return The number; BadForm for a wider type if nobody says how to extend the number.
[[nodiscard]] NumberResult convert(Number const& number, uint8_t width, NumberKind kind);

/// The number as one with a sign.
/// @param number The number.
/// @return Its bits, extended by the highest one.
[[nodiscard]] uint64_t signExtended(Number const& number) noexcept;

} // namespace isoline::dwarf::detail
