// SPDX-License-Identifier: Apache-2.0
#pragma once

// What a selection row's NEON computes, composed (#537, #538): each instruction it emits as data (one of its
// operands, in order or exchanged; its steps, StepRows.def) run by its meaning (arm64/Meanings.def) in order,
// a float form's Apply by its numeric kernel. Its result is held to its operation's meaning by
// Arm64Sequences.everyIntegerSimdRowHasItsOperationsMeaning and
// Arm64Steps.floatRowsComputeTheirOperationsMeaning.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/StepRows.hpp>
#include <isoline/compiler/arm64/testing/InstructionMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/compiler/machine/testing/KernelEvaluation.hpp>

namespace isoline::compiler::arm64::testing
{

/// The registers and NZCV a composition runs on, by machine::Slot.
struct Machine
{
    std::array<machine::BitVector, machine::SlotCount> slots {}; ///< Each slot's register value.
    machine::BitVector nzcv { .width = 4 };                      ///< The flags.
};

/// One operand of an instruction a composition runs: a register slot, or a value.
struct RunOperand
{
    machine::Slot slot =
        machine::Slot::None; ///< Its register slot (ZeroSlot for the zero register); None for a value.
    uint64_t value = 0;      ///< A value's bits.
};

/// Runs @p form over @p operands as its meaning says, writing its destination (operand 0) and NZCV.
/// @param form The instruction form.
/// @param operands Its operands, its destination first.
/// @param state The registers and flags it reads and writes.
inline void run(Mnemonic form, std::span<RunOperand const> operands, Machine& state)
{
    auto const meaning = meaningOf(form);
    INFO("form " << encodingRow(form).name);
    REQUIRE(meaning.has_value());
    auto const& encoding = encodingRow(form);
    auto variables = std::array<machine::BitVector, InstructionVariables> {};
    for (auto const [index, operand]: core::views::enumerate(operands))
    {
        auto const position = static_cast<std::size_t>(index);
        auto& variable = variables[operandVariableOf(position)];
        if (operand.slot == machine::Slot::None)
            variable = machine::BitVector { .low = operand.value, .width = 64 };
        else if (operand.slot == ZeroSlot)
            variable = machine::BitVector { .width = 64 };
        else
            // A destination it only writes reads as 0; a source (fcmp's first) or a tied one as its value.
            variable = position == 0 && registerRoleOf(encoding, 0) != machine::OperandRole::UseDef
                               && registerRoleOf(encoding, 0) != machine::OperandRole::Use
                           ? machine::BitVector { .width = 128 }
                           : state.slots[std::to_underlying(operand.slot)];
    }
    variables[FlagsVariable] = state.nzcv;
    if (meaning->flags)
        state.nzcv = machine::testing::evaluateWithKernels(meaning->nodes, *meaning->flags, variables);
    if (meaning->result && operands[0].slot != ZeroSlot)
        state.slots[std::to_underlying(operands[0].slot)] =
            machine::testing::evaluateWithKernels(meaning->nodes, *meaning->result, variables);
}

/// The operand @p operand of a step: its InstructionImmediate of @p constants (each operand's constant), a
/// lane amount masked to @p lanes bits.
/// @return What run() reads for it.
inline RunOperand runOperandOf(machine::StepOperand const& operand,
                               std::span<uint64_t const> constants,
                               uint64_t lanes)
{
    switch (operand.slot)
    {
        case machine::Slot::Immediate:
        case machine::Slot::Condition: return RunOperand { .value = static_cast<uint64_t>(operand.value) };
        case machine::Slot::Pool: // a row constant
            return RunOperand { .value = RowConstantTable[static_cast<std::size_t>(operand.value)] };
        case machine::Slot::InstructionImmediate: {
            REQUIRE(static_cast<ImmediateSource>(operand.value) == ImmediateSource::OperandConstant);
            auto const transform = static_cast<ImmediateTransform>(operand.b);
            return RunOperand { .value = static_cast<uint64_t>(transformedImmediate(
                                    transform,
                                    constants[operand.a],
                                    transform == ImmediateTransform::LaneAmount ? lanes : 32)) };
        }
        default: return RunOperand { .slot = operand.slot };
    }
}

/// Whether @p kind is data whose instructions compose: the kinds composedResultOf() runs.
[[nodiscard]] constexpr bool composes(EmitterKind kind) noexcept
{
    return kind == EmitterKind::Steps;
}

/// Whether a step of @p row reads what composedResultOf() is not given of its IR instruction: an immediate
/// (a float constant's bits), a fact other than a shift count's (its type's width), or a trap site's
/// condition: such a row's composition waits.
/// @param row A row whose emitter composes().
[[nodiscard]] inline bool readsTheInstruction(SelectionRow const& row)
{
    auto const steps = stepRow(static_cast<StepRowId>(row.emitter.parameter)).used();
    if (!machine::Facts { machine::Fact::CountIsZero }.containsAll(machine::namedFactsOf(steps)))
        return true;
    auto const readsAnImmediate = [](machine::StepOperand const& operand) {
        return operand.slot == machine::Slot::InstructionImmediate
               && static_cast<ImmediateSource>(operand.value) == ImmediateSource::Immediate;
    };
    return std::ranges::any_of(steps, [&](machine::Step const& step) {
        return step.kind == machine::StepKind::Trap
               || std::ranges::any_of(std::span { step.operands }.first(step.count), readsAnImmediate);
    });
}

/// The forms @p row emits, each a step's form in the row's: what composedResultOf() runs.
/// @param row A row whose emitter composes().
[[nodiscard]] inline std::vector<Mnemonic> formsOf(SelectionRow const& row)
{
    auto const& emitter = row.emitter;
    if (emitter.kind != EmitterKind::Steps)
        return { emitter.form };
    auto forms = std::vector<Mnemonic> {};
    for (auto const& step: stepRow(static_cast<StepRowId>(emitter.parameter)).used())
        if (step.kind == machine::StepKind::Instruction)
            forms.push_back(formOf(step, emitter));
    return forms;
}

/// What @p row emits on @p operands (and @p count, a constant shift's), each instruction's meaning in order.
/// @param row A row whose emitter composes().
/// @param operands Operand0 to Operand2's registers.
/// @param count A constant shift's count, its operand 1's constant.
/// @return Its Result slot's value.
inline machine::BitVector composedResultOf(SelectionRow const& row,
                                           std::array<machine::BitVector, 3> const& operands,
                                           uint64_t count)
{
    using machine::Slot;
    auto state = Machine {};
    for (auto const position: std::views::iota(std::size_t { 0 }, operands.size()))
        state.slots[std::to_underlying(Slot::Operand0) + position] = operands[position];
    auto const& emitter = row.emitter;
    auto const constants = std::array<uint64_t, 4> { 0, count, 0, 0 };
    switch (emitter.kind)
    {
        case EmitterKind::Steps: {
            // Each step of the row that applies, a row form's in the selection row's form (#528's E2): a
            // shift's count of 0, modulo its lanes, its alternate's.
            auto const lanes = uint64_t { emitter.lanes };
            auto const facts = lanes != 0 && (count & (lanes - 1)) == 0
                                   ? machine::Facts { machine::Fact::CountIsZero }
                                   : machine::Facts {};
            for (auto const& step: stepRow(static_cast<StepRowId>(emitter.parameter)).used())
            {
                if (!machine::appliesUnder(step, facts) || step.kind == machine::StepKind::Derive)
                    continue; // a Derive step here reserves a register (Derivation::Reserved)
                if (step.kind == machine::StepKind::Bind)
                {
                    // The result bound to the register a step defined.
                    REQUIRE(step.count == 2);
                    state.slots[std::to_underlying(Slot::Result)] =
                        state.slots[std::to_underlying(step.operands[1].slot)];
                    continue;
                }
                if (step.kind == machine::StepKind::Pseudo)
                {
                    // A constant into a General register (Pseudo::MoveConstant), a row constant's bits.
                    REQUIRE(step.form == std::to_underlying(Pseudo::MoveConstant));
                    state.slots[std::to_underlying(step.operands[0].slot)] =
                        machine::BitVector { .low = runOperandOf(step.operands[1], constants, lanes).value,
                                             .width = 64 };
                    continue;
                }
                REQUIRE(step.kind == machine::StepKind::Instruction);
                auto runOperands = std::vector<RunOperand> {};
                for (auto const& operand: std::span(step.operands).first(step.count))
                    runOperands.push_back(runOperandOf(operand, constants, lanes));
                run(formOf(step, emitter), runOperands, state);
            }
            break;
        }
        default: FAIL("an emitter of C++"); break;
    }
    return state.slots[std::to_underlying(Slot::Result)];
}

} // namespace isoline::compiler::arm64::testing
