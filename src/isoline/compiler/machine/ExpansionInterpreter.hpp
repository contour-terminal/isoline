// SPDX-License-Identifier: Apache-2.0
#pragma once

// What both targets' expansion interpreters share (#541's E20): the machine operand each ExpansionSlot names,
// through the target's trait. A target's expandSteps(assembler, steps, trait) walks a body with
// runExpansion() (ExpansionSteps.hpp) and emits each step with its own assembler; the trait says what the
// slots are for the pseudo-instruction at hand. A trait is a class, not a set of std::functions, so that the
// interpreter, a template over it, inlines it. It provides what its bodies read, each member optional:
//
//     std::span<MachineOperand const> operands() const;     Operand0 to Operand5, OperandList
//     ExpansionFacts facts() const;                         `when`, `unless` (none where it has no member)
//     std::size_t countOf(ExpansionIteration) const;        ForEach
//     MachineOperand element(ExpansionElement) const;       Element
//     MachineOperand role(ExpansionRole, uint8_t) const;    Role, Scratch0 and Scratch1
//     (ExpansionRole::Scratch) MachineOperand zero() const;                          Zero int64_t
//     tableImmediate(int32_t) const;                TableImmediate int64_t frameValue(FrameQuantity) const;
//     FrameValue int64_t stateField(int32_t) const;                    StateField MachineOperand
//     physical(int32_t) const;               Physical
//
// A slot whose member the trait lacks is one its pseudo's bodies do not name (Require).

#include <core/Assert.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>

namespace isoline::compiler::machine
{

/// @return The facts @p trait gives its bodies' steps: its facts(), none where it has no such member.
template <typename Trait>
[[nodiscard]] ExpansionFacts expansionFactsOf(Trait const& trait)
{
    if constexpr (requires { trait.facts(); })
        return trait.facts();
    else
        return {};
}

/// @return How many elements @p iteration has, by @p trait's countOf() (Require: it has one).
template <typename Trait>
[[nodiscard]] std::size_t expansionCountOf(Trait const& trait, ExpansionIteration iteration)
{
    if constexpr (requires { trait.countOf(iteration); })
        return trait.countOf(iteration);
    else
    {
        Require(false); // a trait of a body with a ForEach provides its lists
        return 0;
    }
}

/// @return The machine operand @p operand names, through @p trait.
/// @param operand A step's operand.
/// @param trait The target's trait for the pseudo-instruction (the members above).
/// @param element The ForEach element the step is emitted for; none outside a ForEach's body.
template <typename Trait>
[[nodiscard]] MachineOperand expansionOperandOf(ExpansionOperand const& operand,
                                                Trait const& trait,
                                                [[maybe_unused]] std::optional<ExpansionElement> element)
{
    // What the trait gives for the slot, or a refusal where it has no member that gives it.
    auto const operandAt = [&](std::size_t position) -> MachineOperand {
        if constexpr (requires { trait.operands(); })
        {
            auto const operands = trait.operands();
            Require(position < operands.size());
            return operands[position];
        }
        Require(false);
        return {};
    };
    auto const roleOf = [&](ExpansionRole role, uint8_t index) -> MachineOperand {
        if constexpr (requires { trait.role(role, index); })
            return trait.role(role, index);
        Require(false);
        return {};
    };
    switch (operand.slot)
    {
        case ExpansionSlot::Operand0:
        case ExpansionSlot::Operand1:
        case ExpansionSlot::Operand2:
        case ExpansionSlot::Operand3:
        case ExpansionSlot::Operand4:
        case ExpansionSlot::Operand5:
            return operandAt(static_cast<std::size_t>(std::to_underlying(operand.slot)));
        case ExpansionSlot::OperandList: return operandAt(static_cast<std::size_t>(operand.value));
        case ExpansionSlot::Scratch0: return roleOf(ExpansionRole::Scratch, 0);
        case ExpansionSlot::Scratch1: return roleOf(ExpansionRole::Scratch, 1);
        case ExpansionSlot::Role: return roleOf(static_cast<ExpansionRole>(operand.value), operand.index);
        case ExpansionSlot::Immediate: return Immediate { .value = operand.value };
        case ExpansionSlot::Label: return LabelOperand {};
        case ExpansionSlot::Zero:
            if constexpr (requires { trait.zero(); })
                return trait.zero();
            break;
        case ExpansionSlot::TableImmediate:
            if constexpr (requires { trait.tableImmediate(operand.value); })
                return Immediate { .value = trait.tableImmediate(operand.value) };
            break;
        case ExpansionSlot::FrameValue:
            if constexpr (requires { trait.frameValue(FrameQuantity {}); })
                return Immediate { .value = trait.frameValue(static_cast<FrameQuantity>(operand.value)) };
            break;
        case ExpansionSlot::StateField:
            if constexpr (requires { trait.stateField(operand.value); })
                return Immediate { .value = trait.stateField(operand.value) };
            break;
        case ExpansionSlot::Physical:
            if constexpr (requires { trait.physical(operand.value); })
                return trait.physical(operand.value);
            break;
        case ExpansionSlot::Element:
            if constexpr (requires { trait.element(ExpansionElement {}); })
            {
                Require(element.has_value()); // isWellFormedExpansion(): only inside a ForEach
                return trait.element(*element);
            }
            break;
        case ExpansionSlot::None: break;
    }
    Require(false); // a slot the trait gives nothing for, which a well-formed body of its pseudo names not
    return {};
}

} // namespace isoline::compiler::machine
