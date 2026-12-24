// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Unavailable.hpp>

// Numbers as clang describes them to a debugger.
//
// An expression does not say how wide the numbers of the program are. A local of 4 bytes may hold a short,
// with anything above it; before DWARF 5 clang writes nothing where a long long becomes an int, and where an
// int becomes a long long it writes a mask or a few shifts, which in 4 bytes do nothing. The same operators
// then stand for programs with different results. The low bytes of a sum, a product or a mask are right in
// either case; what a shift to the right, a division or a comparison gives is not. So a number knows what is
// certain about its width (Extent), and from which width on it is right (Number::leastWidth).
//
// Two things settle a width. What cannot be of a narrower number shows it: a larger constant, a shift by more
// bits. And a number never becomes wider unsaid: so one that is of 4 bytes now had as many before, up to
// where it was extended.

namespace isoline::dwarf::detail
{

/// What is known about the sign of a number, and where it comes from.
enum class NumberKind : uint8_t
{
    Literal,  ///< Written in the expression: it takes the type it meets.
    Plain,    ///< Read from the program, or an address: nobody says whether it has a sign.
    Unsigned, ///< Converted to a type without a sign, by which a wider number is made of it.
    Signed,   ///< Converted to a type with one.
};

/// How wide the program's number is, of which a Number has the low bits.
enum class Extent : uint8_t
{
    Exact,    ///< As wide as the Number; one of 32 bits that no type is known of may be narrower, too.
    Either,   ///< 8 bytes, which are all here, or 4 of them.
    Unstated, ///< At least as wide as the Number: what a memory cell holds may be a part of the program's.
    Lost,     ///< 8 bytes, of which the upper 4 are not known.
};

/// Whether an offset without a sign carried a number beyond its width, as no address is meant.
enum class Carry : uint8_t
{
    No,
    Yes,
};

/// The bits of the widest number that is computed with.
inline constexpr auto MaxNumberWidth = uint8_t { 64 };

/// A number on the stack of an expression. The one of no arguments is a literal 0.
struct Number
{
    uint64_t bits = 0;                     ///< Its bits; those from width on are 0.
    uint8_t width = MaxNumberWidth;        ///< How many are known, 1 to MaxNumberWidth.
    NumberKind kind = NumberKind::Literal; ///< Its sign.
    Extent extent = Extent::Either;        ///< What is known about the program's width.
    Carry carry = Carry::No;               ///< Whether it is no address any more.
    /// The bits the program's number must have for this one to be right; 0 if any will do.
    uint8_t leastWidth = 0;
};

/// A number, or why there is none.
using NumberResult = std::expected<Number, Unavailable>;

/// Makes a number of a known width.
/// @param bits Its bits, of which those from @p width on are dropped.
/// @param width How many it has.
/// @param kind Its sign.
/// @param extent What is known about the program's width.
/// @return The number.
[[nodiscard]] Number numberOf(uint64_t bits,
                              uint8_t width,
                              NumberKind kind = NumberKind::Plain,
                              Extent extent = Extent::Exact) noexcept;

/// Computes with two numbers.
/// @param op An operator of OperatorKind::Unary, for which both are the same number, or of Binary.
/// @param left The number that was pushed first.
/// @param right The topmost number.
/// @return The result. Reason::Uncertain if it depends on what is not known and cannot be told any more:
/// whether the numbers
///         have a sign, for a comparison and DW_OP_mod, or their width, for a comparison and where the result
///         is extended. So it is for numbers of two widths and for a division by 0.
[[nodiscard]] NumberResult compute(Op op, Number const& left, Number const& right);

/// Adds an offset without a sign, as DW_OP_plus_uconst does.
/// @param number The number.
/// @param offset The offset.
/// @return The sum, whose carry says whether it can be an address.
[[nodiscard]] NumberResult addOffset(Number const& number, uint64_t offset);

/// Converts a number, as DW_OP_convert does between types of integers.
/// @param number The number.
/// @param width The bits of the new type.
/// @param kind Its sign: Plain for the type without a name, of the width of an address.
/// @return The number; Reason::Uncertain for a wider type if nobody says how to extend the number.
[[nodiscard]] NumberResult convert(Number const& number, uint8_t width, NumberKind kind);

/// The number as one with a sign.
/// @param number The number.
/// @return Its bits, extended by the highest one.
[[nodiscard]] uint64_t signExtended(Number const& number) noexcept;

} // namespace isoline::dwarf::detail
