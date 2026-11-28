// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's machine opcodes: what a MachineInstruction's opcode names on this target. The first MnemonicCount
// are the encoding table's rows (Encodings.def), one instruction word each; the rest are pseudo-instructions,
// which expand into rows once registers and the frame are known (Expansion.hpp). Both the branch layout
// (BranchLayout.hpp) and the encoder size and emit a pseudo through that one expansion, so the layout's
// sizes are the encoder's by construction. The selection table (Task 8) and the frame, poll and call
// lowerings (Task 9) append their pseudo-instructions here.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include <isoline/compiler/arm64/Encoder.hpp>

namespace isoline::compiler::arm64
{

/// arm64's pseudo-instructions, each expanded into encoding rows (Expansion.hpp). Their operands, by
/// position, are documented per enumerator.
enum class Pseudo : uint8_t
{
    /// A General Def, then the constant (an Immediate, its bits), then its OperandWidth (an Immediate): the
    /// steps of synthesizeConstant() (Immediates.hpp), one to four words.
    MoveConstant,
    /// The bytes to allocate below sp (an Immediate, a multiple of 16): one sub, or past ProbePageBytes the
    /// probe loop that touches every page on the way down.
    AllocateStack,
};

/// The last Pseudo enumerator.
inline constexpr auto LastPseudo = Pseudo::AllocateStack;

/// How many pseudo-instructions there are.
inline constexpr auto PseudoCount = static_cast<std::size_t>(LastPseudo) + 1;

/// How many machine opcodes arm64 has: every encoding row, then every pseudo-instruction.
inline constexpr auto MachineOpcodeCount = MnemonicCount + PseudoCount;

/// The machine opcode of @p mnemonic.
[[nodiscard]] constexpr uint16_t opcodeOf(Mnemonic mnemonic) noexcept
{
    return std::to_underlying(mnemonic);
}

/// The machine opcode of @p pseudo.
[[nodiscard]] constexpr uint16_t opcodeOf(Pseudo pseudo) noexcept
{
    return static_cast<uint16_t>(MnemonicCount + std::to_underlying(pseudo));
}

/// The encoding row machine opcode @p opcode is; nullopt for a pseudo-instruction.
[[nodiscard]] constexpr std::optional<Mnemonic> mnemonicOf(uint16_t opcode) noexcept
{
    if (opcode >= MnemonicCount)
        return std::nullopt;
    return static_cast<Mnemonic>(opcode);
}

/// The pseudo-instruction machine opcode @p opcode is; nullopt for an encoding row (Require: below
/// MachineOpcodeCount).
[[nodiscard]] constexpr std::optional<Pseudo> pseudoOf(uint16_t opcode) noexcept
{
    if (opcode < MnemonicCount)
        return std::nullopt;
    return static_cast<Pseudo>(opcode - MnemonicCount);
}

static_assert(MachineOpcodeCount <= UINT16_MAX, "every machine opcode fits a MachineInstruction's opcode");

} // namespace isoline::compiler::arm64
