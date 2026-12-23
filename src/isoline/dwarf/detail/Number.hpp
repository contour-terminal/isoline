// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Error.hpp>

// Numbers as clang describes them to a debugger.
//
// An expression does not say how wide the numbers of the program are. Before DWARF 5 clang writes nothing
// where a long long becomes an int; where an int becomes a long long it writes a mask or a few shifts, which
// in 4 bytes do nothing. The same operators then stand for programs with different results, and an int
// computed in 8 bytes is as wrong as a long long computed in 4. The low bytes of a sum, a product or a mask
// are right in either case; what a shift to the right, a division or a comparison gives is not. So a number
// knows what is certain about its width (Extent), and an operator whose result depends on what is not gives
// none.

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
    Exact,    ///< As wide as the Number.
    Either,   ///< 8 bytes, which are all here, or 4 of them.
    Unstated, ///< At least as wide as the Number: what a memory cell holds may be a part of the program's.
    /// 8 bytes, or else what is here is wrong: a result that is another one in 4 bytes.
    OnlyWide,
    Lost, ///< 8 bytes, of which the upper 4 are not known.
};

/// Whether an offset without a sign carried a number beyond its width, as no address is meant.
enum class Carry : uint8_t
{
    No,
    Yes,
};

/// Whether an expression says where the program goes on with the low bytes of a number.
enum class Narrowing : uint8_t
{
    Stated,   ///< It does, by DW_OP_convert.
    Unstated, ///< It does not: DWARF 4 has no operator for it, and clang writes none.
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
};

/// A number, or why there is none.
using NumberResult = std::expected<Number, ErrorCode>;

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
/// @param narrowing Whether a comparison may be one of fewer bytes than its numbers have, as clang makes of
///                  `(short) x != 0`.
/// @return The result. BadForm if it depends on what is not known, the program's width or, for a comparison
/// and
///         DW_OP_mod, whether the numbers have a sign, and for numbers of two widths. LimitReached for a
///         division by zero.
[[nodiscard]] NumberResult compute(Op op, Number const& left, Number const& right, Narrowing narrowing);

/// Adds an offset without a sign, as DW_OP_plus_uconst does.
/// @param number The number.
/// @param offset The offset.
/// @return The sum, whose carry says whether it can be an address.
[[nodiscard]] NumberResult addOffset(Number const& number, uint64_t offset);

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
