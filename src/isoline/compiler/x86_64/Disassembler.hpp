// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's disassembler for what the compiler emits, decoded from the encoding table the encoder interprets
// (Encodings.def): a row matches bytes when its prefix, REX.W, opcode (with a register or a condition code in
// its last byte where its form puts one), ModRM extension and ModRM.rm's register-or-memory agree, and its
// columns then say where each operand lies. There is no second source of truth: an instruction the table has
// no row for is no instruction here, and a row added to the table is decoded without code of its own. The
// text is the encoding oracle's spelling (InstructionText.hpp), so that encode → decode → text round-trips to
// llvm-mc's Intel syntax for every golden sample (Disassembler_test, tests/encoding's disassembler oracle).

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <isoline/compiler/machine/Disassembly.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>

namespace isoline::compiler::x86_64
{

/// One instruction decoded: its row, its explicit operands as encode() takes them, and its length.
struct DecodedInstruction
{
    Mnemonic mnemonic = Mnemonic {}; ///< The row.
    std::array<machine::MachineOperand, MaximumExplicitOperands>
        operands {};          ///< Its operands; operandCount used.
    uint8_t operandCount = 0; ///< How many explicit operands it has.
    uint8_t length = 0;       ///< Its bytes.
    /// A label operand's (a LabelOperand of block 0), or a rip-relative operand's (a ConstantOperand of slot
    /// 0), displacement from the instruction's end; 0 without one.
    int64_t relative = 0;
    EvexOptions evex {}; ///< An EVEX instance's write mask, {z} and broadcast (P5b D24); none otherwise.

    /// The decoded operands.
    [[nodiscard]] std::span<machine::MachineOperand const> explicitOperands() const noexcept
    {
        return std::span { operands }.first(operandCount);
    }
};

/// Why bytes decode to no instruction.
enum class DecodeFailure : uint8_t
{
    Truncated,          ///< The bytes end within the instruction.
    NoRow,              ///< No row of the encoding table encodes them.
    UnencodableOperand, ///< A row matches, but an operand is one the encoder never emits (ah … bh, an
                        ///< absolute address).
};

/// The name of @p failure, for diagnostics.
[[nodiscard]] std::string_view describe(DecodeFailure failure) noexcept;

/// Decodes the instruction @p bytes start with.
/// @param bytes The code from the instruction on.
/// @return The instruction; or why the bytes are none of the table's.
[[nodiscard]] std::expected<DecodedInstruction, DecodeFailure> decodeInstruction(
    std::span<uint8_t const> bytes);

/// The text of @p instruction, as llvm-mc's Intel syntax spells it (instructionText()).
[[nodiscard]] std::string textOf(DecodedInstruction const& instruction);

/// The instruction at @p offset of @p code, disassembled: the machine::Disassembler of x86-64.
/// @param code The code.
/// @param offset Where the instruction starts (Require: within @p code).
/// @return It, with the code offset a branch or a rip-relative operand reaches; none for undecodable bytes.
[[nodiscard]] std::optional<machine::DisassembledInstruction> disassembleAt(std::span<std::byte const> code,
                                                                            uint64_t offset);

} // namespace isoline::compiler::x86_64
