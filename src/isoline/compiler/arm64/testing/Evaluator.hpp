// SPDX-License-Identifier: Apache-2.0
#pragma once

// An evaluator of straight-line selected arm64 code: the subset of encoding rows the guard lowerings emit
// (LoweringMemory.cpp), over virtual registers of 64 bits and the flags N, Z, C and V, with every trap branch
// recorded and then passed by, as code running ahead of a mispredicted branch passes it. So a guard is
// executed on concrete inputs and both its trap and the pointer its csel leaves are observed, independently
// of the selector that emitted it, as x86-64's testing/Evaluator.hpp does for P5. A row the evaluator does
// not know, or a flag read before any instruction set it, fails the evaluation rather than guess. Test
// support, linked into no shipped binary.

#include <core/Assert.hpp>

#include <bit>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <utility>
#include <variant>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::compiler::arm64::testing
{

/// What an evaluation saw.
struct Evaluation
{
    std::optional<runtime::TrapCode> trap {};  ///< The first trap branch taken; none when none was.
    std::optional<uint64_t> subject {};        ///< That trap's subject, for TrapIfSubject.
    std::map<uint32_t, uint64_t> registers {}; ///< Every virtual register's final value.
    /// How many instructions the evaluator did not know, or found reading flags nothing set: 0 for a complete
    /// evaluation.
    uint32_t misunderstood = 0;
    uint32_t barriers = 0; ///< How many csdb it passed.

    /// The value of @p reg (Require: defined).
    [[nodiscard]] uint64_t valueOf(machine::VirtualRegister reg) const
    {
        auto const found = registers.find(std::to_underlying(reg));
        Require(found != registers.end());
        return found->second;
    }
};

/// Reads 8, 4, 2 or 1 bytes at an address, for a load the code makes.
using MemoryReader = std::function<uint64_t(uint64_t address, uint32_t bytes)>;

/// NZCV, as the flag-setting rows leave them.
struct EvaluatedFlags
{
    bool isNegative = false;  ///< N.
    bool isZero = false;      ///< Z.
    bool hasCarry = false;    ///< C.
    bool hasOverflow = false; ///< V.
};

/// Whether @p condition holds on @p flags (the ARM ARM's ConditionHolds()).
[[nodiscard]] constexpr bool conditionHolds(ConditionCode condition, EvaluatedFlags flags) noexcept
{
    switch (condition)
    {
        case ConditionCode::Equal: return flags.isZero;
        case ConditionCode::NotEqual: return !flags.isZero;
        case ConditionCode::CarrySet: return flags.hasCarry;
        case ConditionCode::CarryClear: return !flags.hasCarry;
        case ConditionCode::Minus: return flags.isNegative;
        case ConditionCode::Plus: return !flags.isNegative;
        case ConditionCode::Overflow: return flags.hasOverflow;
        case ConditionCode::NoOverflow: return !flags.hasOverflow;
        case ConditionCode::Higher: return flags.hasCarry && !flags.isZero;
        case ConditionCode::LowerOrSame: return !flags.hasCarry || flags.isZero;
        case ConditionCode::GreaterOrEqual: return flags.isNegative == flags.hasOverflow;
        case ConditionCode::Less: return flags.isNegative != flags.hasOverflow;
        case ConditionCode::Greater: return !flags.isZero && flags.isNegative == flags.hasOverflow;
        case ConditionCode::LessOrEqual: return flags.isZero || flags.isNegative != flags.hasOverflow;
        case ConditionCode::Always:
        case ConditionCode::Never: return true;
    }
    return true;
}

/// The flags of @p a + @p b + @p carryIn at 64 bits, and the sum.
[[nodiscard]] constexpr std::pair<uint64_t, EvaluatedFlags> addWithFlags(uint64_t a,
                                                                         uint64_t b,
                                                                         uint64_t carryIn) noexcept
{
    auto const sum = a + b + carryIn;
    auto const carried = sum < a || (carryIn != 0 && sum == a);
    auto const overflowed = ((~(a ^ b) & (a ^ sum)) >> 63U) != 0;
    return { sum,
             EvaluatedFlags { .isNegative = (sum >> 63U) != 0,
                              .isZero = sum == 0,
                              .hasCarry = carried,
                              .hasOverflow = overflowed } };
}

/// One evaluation in progress: the registers, the flags, and what it saw.
class Evaluator
{
  public:
    /// An evaluation from @p inputs (virtual register number → value), its loads read by @p read.
    Evaluator(std::map<uint32_t, uint64_t> inputs, MemoryReader read):
        _evaluation { .registers = std::move(inputs) }, _read { std::move(read) }
    {
    }

    /// Evaluates the instruction of @p opcode with @p operands.
    void step(uint16_t opcode, std::span<machine::MachineOperand const> operands)
    {
        if (auto const pseudo = pseudoOf(opcode))
            stepPseudo(*pseudo, operands);
        else
            stepRow(*mnemonicOf(opcode), operands);
    }

    /// What it saw.
    [[nodiscard]] Evaluation const& evaluation() const noexcept { return _evaluation; }

  private:
    [[nodiscard]] static bool isZeroRegister(machine::RegisterName const& name) noexcept
    {
        return name.kind == machine::RegisterKind::Physical
               && name.registerClass == machine::RegisterClass::General
               && name.number == std::to_underlying(GeneralRegister::Zero);
    }

    [[nodiscard]] uint64_t valueOf(machine::MachineOperand const& operand) const
    {
        if (auto const* immediate = std::get_if<machine::Immediate>(&operand))
            return static_cast<uint64_t>(immediate->value);
        auto const& name = std::get<machine::RegisterOperand>(operand).name;
        if (isZeroRegister(name))
            return 0;
        Require(name.kind == machine::RegisterKind::Virtual);
        return _evaluation.registers.at(name.number);
    }

    void write(machine::MachineOperand const& operand, uint64_t value)
    {
        auto const& name = std::get<machine::RegisterOperand>(operand).name;
        if (!isZeroRegister(name))
            _evaluation.registers[name.number] = value;
    }

    [[nodiscard]] uint64_t addressOf(machine::MachineOperand const& operand) const
    {
        auto const& memory = std::get<machine::MemoryOperand>(operand);
        auto address = static_cast<uint64_t>(memory.displacement);
        if (memory.base.kind == machine::RegisterKind::Virtual)
            address += _evaluation.registers.at(memory.base.number);
        if (memory.index.kind == machine::RegisterKind::Virtual)
        {
            auto index = _evaluation.registers.at(memory.index.number);
            if (memory.extension == machine::IndexExtension::ZeroExtend32)
                index &= 0xFFFF'FFFFU;
            address += index * memory.scale;
        }
        return address;
    }

    [[nodiscard]] bool holds(machine::MachineOperand const& operand)
    {
        if (!_flags)
        {
            ++_evaluation.misunderstood;
            return false;
        }
        return conditionHolds(static_cast<ConditionCode>(valueOf(operand)), *_flags);
    }

    void load(machine::MachineOperand const& destination, machine::MachineOperand const& at, uint32_t bytes)
    {
        Require(static_cast<bool>(_read));
        write(destination, _read(addressOf(at), bytes));
    }

    void stepPseudo(Pseudo pseudo, std::span<machine::MachineOperand const> operands)
    {
        switch (pseudo)
        {
            case Pseudo::MoveConstant: {
                auto const isWord = valueOf(operands[2]) == std::to_underlying(OperandWidth::W32);
                write(operands[0], valueOf(operands[1]) & (isWord ? 0xFFFF'FFFFU : ~uint64_t { 0 }));
                return;
            }
            case Pseudo::TrapIf:
            case Pseudo::TrapIfSubject:
                if (holds(operands[0]) && !_evaluation.trap)
                {
                    _evaluation.trap = static_cast<runtime::TrapCode>(valueOf(operands[1]));
                    if (pseudo == Pseudo::TrapIfSubject)
                        _evaluation.subject = valueOf(operands[2]);
                }
                return;
            case Pseudo::TrapIfZeroSubject:
                if (valueOf(operands[0]) == 0 && !_evaluation.trap)
                {
                    _evaluation.trap = static_cast<runtime::TrapCode>(valueOf(operands[1]));
                    // Of an I32, the low half alone: its register's high half may hold anything.
                    auto const isWord = static_cast<OperandWidth>(valueOf(operands[3])) == OperandWidth::W32;
                    _evaluation.subject =
                        valueOf(operands[2]) & (isWord ? uint64_t { 0xFFFF'FFFF } : ~uint64_t { 0 });
                }
                return;
            default: ++_evaluation.misunderstood; return;
        }
    }

    void stepRow(Mnemonic mnemonic, std::span<machine::MachineOperand const> operands)
    {
        switch (mnemonic)
        {
            case Mnemonic::AddX: write(operands[0], valueOf(operands[1]) + valueOf(operands[2])); return;
            case Mnemonic::AddImmediateX:
                write(operands[0],
                      valueOf(operands[1]) + (valueOf(operands[2]) << (12U * valueOf(operands[3]))));
                return;
            case Mnemonic::AddImmediateW:
                // A W write: the sum's low 32 bits, zero-extended.
                write(operands[0],
                      (valueOf(operands[1]) + (valueOf(operands[2]) << (12U * valueOf(operands[3]))))
                          & 0xFFFF'FFFFU);
                return;
            case Mnemonic::AddExtendedX:
                // uxtw, the one extension the lowerings take.
                if (valueOf(operands[3]) != 0b010)
                    ++_evaluation.misunderstood;
                write(operands[0], valueOf(operands[1]) + (valueOf(operands[2]) & 0xFFFF'FFFFU));
                return;
            case Mnemonic::AddShiftedX:
                if (valueOf(operands[3]) != 0)
                    ++_evaluation.misunderstood;
                write(operands[0], valueOf(operands[1]) + (valueOf(operands[2]) << valueOf(operands[4])));
                return;
            case Mnemonic::AddsX:
                setFlags(operands[0], valueOf(operands[1]), valueOf(operands[2]), 0);
                return;
            case Mnemonic::SubsX:
                setFlags(operands[0], valueOf(operands[1]), ~valueOf(operands[2]), 1);
                return;
            case Mnemonic::SubsExtendedX:
                // uxtw, the one extension the lowerings take: checkMemoryIndex's bound − uxtw(index).
                if (valueOf(operands[3]) != 0b010)
                    ++_evaluation.misunderstood;
                setFlags(operands[0], valueOf(operands[1]), ~(valueOf(operands[2]) & 0xFFFF'FFFFU), 1);
                return;
            case Mnemonic::SubsImmediateX:
                setFlags(operands[0],
                         valueOf(operands[1]),
                         ~(valueOf(operands[2]) << (12U * valueOf(operands[3]))),
                         1);
                return;
            case Mnemonic::AndsImmediateX: {
                // The immediate as the bit mask it encodes; C and V cleared.
                auto const result = valueOf(operands[1]) & valueOf(operands[2]);
                write(operands[0], result);
                _flags = EvaluatedFlags { .isNegative = (result >> 63U) != 0, .isZero = result == 0 };
            }
                return;
            case Mnemonic::AndsImmediateW: {
                // Of the low words, zero-extended; C and V cleared.
                auto const result = valueOf(operands[1]) & valueOf(operands[2]) & 0xFFFF'FFFFU;
                write(operands[0], result);
                _flags = EvaluatedFlags { .isNegative = (result >> 31U) != 0, .isZero = result == 0 };
            }
                return;
            case Mnemonic::OrrW:
                write(operands[0], (valueOf(operands[1]) | valueOf(operands[2])) & 0xFFFF'FFFFU);
                return;
            case Mnemonic::UbfmX: write(operands[0], unsignedBitfield(operands)); return;
            case Mnemonic::MaddX:
                write(operands[0], valueOf(operands[3]) + (valueOf(operands[1]) * valueOf(operands[2])));
                return;
            case Mnemonic::CselX:
                write(operands[0], holds(operands[3]) ? valueOf(operands[1]) : valueOf(operands[2]));
                return;
            case Mnemonic::CselW:
                write(operands[0],
                      (holds(operands[3]) ? valueOf(operands[1]) : valueOf(operands[2])) & 0xFFFF'FFFFU);
                return;
            case Mnemonic::SubsW: {
                // Of the low words, zero-extended: C where no borrow, V where the signed difference
                // overflows.
                auto const left = valueOf(operands[1]) & 0xFFFF'FFFFU;
                auto const right = valueOf(operands[2]) & 0xFFFF'FFFFU;
                auto const result = (left - right) & 0xFFFF'FFFFU;
                write(operands[0], result);
                _flags =
                    EvaluatedFlags { .isNegative = (result >> 31U) != 0,
                                     .isZero = result == 0,
                                     .hasCarry = left >= right,
                                     .hasOverflow = ((((left ^ right) & (left ^ result)) >> 31U) & 1U) != 0 };
            }
                return;
            case Mnemonic::CsinvX:
                write(operands[0], holds(operands[3]) ? valueOf(operands[1]) : ~valueOf(operands[2]));
                return;
            case Mnemonic::Csdb: ++_evaluation.barriers; return;
            case Mnemonic::LdrX:
            case Mnemonic::LdrXRegister:
            case Mnemonic::LdurX: load(operands[0], operands[1], 8); return;
            case Mnemonic::LdpX:
                // Two adjacent words: the first's, then the one right above it.
                load(operands[0], operands[2], 8);
                write(operands[1], _read(addressOf(operands[2]) + 8, 8));
                return;
            case Mnemonic::LdrW:
            case Mnemonic::LdrWRegister: load(operands[0], operands[1], 4); return;
            default: ++_evaluation.misunderstood; return;
        }
    }

    /// adds, or subs as the addition of the inverse plus 1: the sum into @p destination, NZCV into the flags.
    void setFlags(machine::MachineOperand const& destination, uint64_t a, uint64_t b, uint64_t carryIn)
    {
        auto const [sum, set] = addWithFlags(a, b, carryIn);
        write(destination, sum);
        _flags = set;
    }

    /// ubfm: ubfx where imms ≥ immr, ubfiz (a left shift of the low bits) otherwise.
    [[nodiscard]] uint64_t unsignedBitfield(std::span<machine::MachineOperand const> operands) const
    {
        auto const value = valueOf(operands[1]);
        auto const rotation = valueOf(operands[2]);
        auto const top = valueOf(operands[3]);
        auto const field = [](uint64_t bits) {
            return bits >= 64 ? ~uint64_t { 0 } : (uint64_t { 1 } << bits) - 1;
        };
        return top >= rotation ? (value >> rotation) & field(top - rotation + 1)
                               : (value & field(top + 1)) << (64 - rotation);
    }

    Evaluation _evaluation;
    MemoryReader _read;
    std::optional<EvaluatedFlags> _flags {};
};

/// Evaluates @p block of @p function from @p inputs (virtual register number → value), its loads read by
/// @p read.
inline Evaluation evaluate(machine::MachineFunction const& function,
                           machine::BlockId block,
                           std::map<uint32_t, uint64_t> inputs,
                           MemoryReader const& read = {})
{
    auto evaluator = Evaluator { std::move(inputs), read };
    for (auto const index: function.instructions(block))
        evaluator.step(function.instruction(index).opcode, function.operands(index));
    return evaluator.evaluation();
}

} // namespace isoline::compiler::arm64::testing
