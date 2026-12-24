// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include <isoline/dwarf/Constants.hpp>

namespace isoline::dwarf::detail
{

/// How many bytes a value takes.
enum class ValueShape : uint8_t
{
    Fixed,        ///< The row's size, which may be 0.
    Address,      ///< The unit's address size.
    Leb,          ///< An unsigned LEB128 number.
    SignedLeb,    ///< A signed one: some of them are no unsigned number that fits 64 bits.
    LebThenFixed, ///< An unsigned LEB128 number, then the row's size.
    Text,         ///< Up to a zero byte.
    SizedBlock,   ///< A length of the row's size, then so many bytes.
    LebBlock,     ///< A LEB128 length, then so many bytes.
    Indirect,     ///< A form as a LEB128 number, then a value in that form.
};

/// What a value is, and so which accessor of Attribute reads it.
enum class ValueKind : uint8_t
{
    Unsupported,
    Address,
    AddressIndex,
    Bytes,
    Data, ///< A number of fixed size, with or without a sign.
    Expression,
    Flag,
    FlagPresent,
    ImplicitNumber,
    InfoReference, ///< From the start of .debug_info.
    LineText,      ///< An offset into .debug_line_str.
    LocationListIndex,
    Offset,
    RangeListIndex,
    SignedNumber,
    Text, ///< The string itself.
    TextIndex,
    TextOffset,    ///< An offset into .debug_str.
    UnitReference, ///< From the start of the unit.
    UnsignedNumber,
};

/// One form: its size and its meaning.
struct FormRow
{
    Form form;        ///< The form this row describes.
    ValueShape shape; ///< How many bytes a value takes.
    uint8_t size;     ///< The bytes of a fixed value or of a block's length.
    ValueKind kind;   ///< What a value is.
};

/// The row of a form.
/// @param form The form.
/// @return Its row, or nullptr for a form nothing is known about.
[[nodiscard]] FormRow const* rowOf(Form form) noexcept;

} // namespace isoline::dwarf::detail
