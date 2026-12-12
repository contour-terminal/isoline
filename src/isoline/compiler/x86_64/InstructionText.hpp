// SPDX-License-Identifier: Apache-2.0
#pragma once

// An instruction of the encoding table as Intel syntax spells it, the way llvm-mc prints it: its row's
// template with its operands. One spelling for both sides of the encoding oracle's reading: the intended text
// of a sample (EncodingSamples.hpp) and the disassembler's text of decoded bytes (Disassembler.hpp). It knows
// nothing of the encoder or the decoder: it renders operands, never bytes, so the oracle still compares what
// llvm-mc reads in the bytes with what was meant.

#include <cstdint>
#include <span>
#include <string>

#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>

namespace isoline::compiler::x86_64
{

/// The text of an instruction of form @p mnemonic: its row's Intel template with @p operands, spelled as
/// llvm-mc prints them (registers by their width, `qword ptr [r12 + 8*rax - 128]`, `[rip + 8]`, decimal
/// immediates, a 32-bit operation's immediate unsigned, a branch's displacement from the instruction's end).
/// @param mnemonic The form.
/// @param operands Its explicit operands, in its form's order (Require: as many as the form has).
/// @param relative A label operand's, or a rip-relative operand's, displacement from the instruction's end.
/// @return The text.
[[nodiscard]] std::string instructionText(Mnemonic mnemonic,
                                          std::span<machine::MachineOperand const> operands,
                                          int64_t relative);

/// The text of an EVEX instance of form @p mnemonic (P5b D24): instructionText()'s, with @p options' write
/// mask and {z} after the destination (`xmm16 {k1} {z}`) and a broadcast memory operand spelled as its
/// element and lanes (`dword ptr [rax]{1to4}`).
/// @param mnemonic The form.
/// @param operands Its explicit operands, in its form's order (Require: as many as the form has).
/// @param relative A label operand's, or a rip-relative operand's, displacement from the instruction's end.
/// @param options What the instance asks of EVEX.
/// @return The text.
[[nodiscard]] std::string instructionText(Mnemonic mnemonic,
                                          std::span<machine::MachineOperand const> operands,
                                          int64_t relative,
                                          EvexOptions const& options);

} // namespace isoline::compiler::x86_64
