// SPDX-License-Identifier: Apache-2.0
#pragma once

// What a target's disassembler tells the code dumps (compiler/CodeDump.hpp) of one instruction: its length,
// its text, and the code offset a branch or a pc-relative operand of it reaches. Each target decodes from its
// own encoding table (x86_64/Disassembler.hpp), and compiler/CodeDump.cpp names it in one row per
// architecture; P6 appends arm64's.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace isoline::compiler::machine
{

/// One instruction, disassembled.
struct DisassembledInstruction
{
    uint32_t length = 0;            ///< Its bytes.
    std::string text;               ///< Its text, as the target's reference assembler spells it.
    std::optional<uint64_t> target; ///< The code offset its branch or pc-relative operand reaches, if any.
};

/// Disassembles the instruction at @p offset of @p code.
/// @return It; none for bytes that are no instruction the target's encoding table holds.
using Disassembler = std::optional<DisassembledInstruction> (*)(std::span<std::byte const> code,
                                                                uint64_t offset);

} // namespace isoline::compiler::machine
