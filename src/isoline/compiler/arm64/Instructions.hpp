// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's machine opcodes: what a MachineInstruction's opcode names on this target. The first MnemonicCount
// are the encoding table's rows (Encodings.def), one instruction word each; the rest are pseudo-instructions,
// which expand into rows once registers and the frame are known (Expansion.hpp). Both the branch layout
// (BranchLayout.hpp) and the encoder size and emit a pseudo through that one expansion, so the layout's
// sizes are the encoder's by construction. The selection table (Task 8) and the frame, poll and call
// lowerings (Task 9) append their pseudo-instructions here.
//
// What an opcode asks of its operands (constraintsOf()), which the machine verifier and the register
// allocator read, follows from the rows too: an encoding row's register slots give each operand its class,
// and the field it goes into its role (a destination written, a source read, a load's transfer register
// written and a store's read); a memory slot is a Use of its base. A pseudo-instruction's are its PseudoTable
// row's.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/machine/Registers.hpp>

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

/// The most operands an opcode's constraints describe: an encoding row's explicit operands (arm64 names every
/// register an instruction reads or writes in its word, so none is implicit).
inline constexpr auto MaximumConstrainedOperands = MaximumExplicitOperands;

/// An opcode's operand constraints, by machine operand position.
struct OpcodeConstraints
{
    std::array<machine::OperandConstraint, MaximumConstrainedOperands> rows {}; ///< The first count used.
    uint8_t count = 0;                                                          ///< How many operands.
};

/// Whether @p row loads into its transfer registers (ldr, ldur, ldp, …) rather than storing them or testing
/// one (str, cbz, tbz): by its llvm-mc spelling, which the encoding oracle checks the row's word against.
[[nodiscard]] constexpr bool isLoad(EncodingRow const& row) noexcept
{
    return row.llvmTemplate.starts_with("ld");
}

/// What @p row does with the register of its explicit operand @p operand, by the field it goes into.
[[nodiscard]] constexpr machine::OperandRole registerRoleOf(EncodingRow const& row,
                                                            std::size_t operand) noexcept
{
    switch (operandField(row, operand))
    {
        case Field::Destination:
            return row.destination == DestinationUse::Kept ? machine::OperandRole::UseDef
                                                           : machine::OperandRole::Def;
        case Field::Transfer:
        case Field::SecondTransfer:
            return isLoad(row) ? machine::OperandRole::Def : machine::OperandRole::Use;
        default: return machine::OperandRole::Use;
    }
}

/// What an operand slot of one OperandRole is to the machine layer.
enum class SlotKind : uint8_t
{
    Unread,  ///< An immediate, a condition or a label: a constraint row that is not read.
    General, ///< A General register, its role by its field (registerRoleOf()).
    Float,   ///< A Float register, its role by its field.
    Memory,  ///< A memory operand: a Use of its base.
};

/// One OperandRole's slot kind.
struct SlotKindRow
{
    OperandRole role; ///< The role; equal to the row's index.
    SlotKind kind;    ///< What its slot is.
};

/// Every OperandRole's slot kind, in enumerator order.
inline constexpr auto SlotKindTable = std::to_array<SlotKindRow>({
    { .role = OperandRole::GeneralOrZero, .kind = SlotKind::General },
    { .role = OperandRole::GeneralOrStack, .kind = SlotKind::General },
    { .role = OperandRole::Float, .kind = SlotKind::Float },
    { .role = OperandRole::Immediate, .kind = SlotKind::Unread },
    { .role = OperandRole::Condition, .kind = SlotKind::Unread },
    { .role = OperandRole::Label, .kind = SlotKind::Unread },
    { .role = OperandRole::Memory, .kind = SlotKind::Memory },
});

static_assert(
    [] {
        if (SlotKindTable.size() != std::to_underlying(OperandRole::Memory) + std::size_t { 1 })
            return false;
        for (auto const index: std::views::iota(std::size_t { 0 }, SlotKindTable.size()))
            if (std::to_underlying(SlotKindTable[index].role) != index)
                return false;
        return true;
    }(),
    "SlotKindTable must hold one row per OperandRole, at the index of its enumerator");

/// The constraints of @p row's machine instruction, by its slots' kinds: each register slot its role and
/// class; a memory slot a memory-capable Use, whose base the instruction reads (a pre- or post-index form's
/// write-back is the prologue's and epilogue's, which the encoder emits, never the selector); an immediate,
/// condition or label a row that is not read.
[[nodiscard]] constexpr OpcodeConstraints constraintsOf(EncodingRow const& row) noexcept
{
    auto constraints = OpcodeConstraints {};
    for (auto const index: std::views::iota(std::size_t { 0 }, row.slots.size()))
    {
        auto& constraint = constraints.rows[constraints.count++];
        auto const kind = SlotKindTable[std::to_underlying(row.slots[index].role)].kind;
        if (kind == SlotKind::Memory)
            constraint = machine::OperandConstraint { .role = machine::OperandRole::Use,
                                                      .registerClass = machine::RegisterClass::General,
                                                      .memory = machine::AllowsMemory::Yes };
        else if (kind != SlotKind::Unread)
            constraint =
                machine::OperandConstraint { .role = registerRoleOf(row, index),
                                             .registerClass = kind == SlotKind::Float
                                                                  ? machine::RegisterClass::Float
                                                                  : machine::RegisterClass::General };
    }
    return constraints;
}

static_assert(
    [] {
        for (auto const& row: EncodingTable)
        {
            auto const hasMemory = std::ranges::any_of(
                row.slots, [](OperandSlot const& slot) { return slot.role == OperandRole::Memory; });
            if (hasMemory && !isLoad(row) && !row.llvmTemplate.starts_with("st"))
                return false;
            if (!hasMemory && isLoad(row))
                return false;
        }
        return true;
    }(),
    "every EncodingTable row with a memory operand must load (ld…) or store (st…), and only those load");

/// One pseudo-instruction: its name and what it asks of its operands.
struct PseudoRow
{
    Pseudo pseudo;                 ///< The pseudo-instruction; equal to the row's index.
    std::string_view name;         ///< Its name.
    OpcodeConstraints constraints; ///< Its operands' constraints, by position.
};

/// Every pseudo-instruction, in Pseudo order.
inline constexpr auto PseudoTable = std::to_array<PseudoRow>({
    { .pseudo = Pseudo::MoveConstant,
      .name = "MoveConstant",
      .constraints = { .rows = { machine::OperandConstraint { .role = machine::OperandRole::Def,
                                                              .registerClass =
                                                                  machine::RegisterClass::General } },
                       .count = 1 } },
    // Its one operand is an Immediate, whose row is not read.
    { .pseudo = Pseudo::AllocateStack, .name = "AllocateStack", .constraints = { .rows = {}, .count = 1 } },
});

static_assert(
    [] {
        if (PseudoTable.size() != PseudoCount)
            return false;
        for (auto const index: std::views::iota(std::size_t { 0 }, PseudoTable.size()))
            if (std::to_underlying(PseudoTable[index].pseudo) != index)
                return false;
        return true;
    }(),
    "PseudoTable must hold one row per Pseudo, at the index of its enumerator");

/// Every machine opcode's constraints, in opcode order: the encoding rows', then the pseudo-instructions'.
inline constexpr auto OpcodeConstraintTable = [] {
    auto table = std::array<OpcodeConstraints, MachineOpcodeCount> {};
    for (auto const& row: EncodingTable)
        table[opcodeOf(row.mnemonic)] = constraintsOf(row);
    for (auto const& row: PseudoTable)
        table[opcodeOf(row.pseudo)] = row.constraints;
    return table;
}();

/// What machine opcode @p opcode asks of its operands, by position (Require: below MachineOpcodeCount).
[[nodiscard]] constexpr std::span<machine::OperandConstraint const> constraintsOf(uint16_t opcode) noexcept
{
    auto const& constraints = OpcodeConstraintTable[opcode];
    return std::span { constraints.rows }.first(constraints.count);
}

/// The name of machine opcode @p opcode: its encoding row's, or its pseudo-instruction's.
[[nodiscard]] constexpr std::string_view opcodeName(uint16_t opcode) noexcept
{
    if (auto const mnemonic = mnemonicOf(opcode))
        return encodingRow(*mnemonic).name;
    return PseudoTable[std::to_underlying(*pseudoOf(opcode))].name;
}

} // namespace isoline::compiler::arm64
