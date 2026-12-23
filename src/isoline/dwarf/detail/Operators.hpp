// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Error.hpp>

namespace isoline::dwarf::detail
{

/// What an operator of an expression does.
enum class OperatorKind : uint8_t
{
    Unsupported, ///< Known, so that it can be stepped over, but its result is not.
    Nop,
    PushLiteral,      ///< The operator's own number, counted from Op::Lit0.
    PushConstant,     ///< Its operand.
    PushAddress,      ///< Its operand, an address.
    PushAddressIndex, ///< The address whose number is its operand.
    PushFrameOffset,  ///< The frame base and its operand.
    PushCallFrameAddress,
    NameRegister, ///< The variable is in a register.
    PushRegister, ///< The content of a register, and an operand.
    PushWasm,     ///< The content of a Wasm local, global or operand.
    Duplicate,
    Drop,
    Over,
    Pick,
    Swap,
    Rotate,
    Unary,       ///< Computes with the topmost value.
    Binary,      ///< Computes with the two topmost values.
    AddConstant, ///< Adds its operand.
    Dereference,
    DereferenceSized,
    Convert,
    Skip,
    Branch,
    ImplicitValue,
    StackValue,
    Piece,
    BitPiece,
};

/// An operator with its operands.
struct Operator
{
    Op op = Op::Nop;                       ///< The operator.
    OperatorKind kind = OperatorKind::Nop; ///< What it does.
    std::array<uint64_t, 2> operands {};   ///< Its numbers; one with a sign is extended by it.
    std::span<std::byte const> block {};   ///< Its bytes, of an operator that has some.
};

/// Reads one operator with all its operands.
/// @param expression Where it begins; afterwards behind it.
/// @param addressSize The unit's.
/// @return The operator; UnsupportedForm for one whose operands are not known, behind which nothing can be
///         read; Truncated or BadForm for operands that cannot be read.
[[nodiscard]] Expected<Operator> readOperator(ByteReader& expression, uint8_t addressSize);

} // namespace isoline::dwarf::detail
