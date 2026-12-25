// SPDX-License-Identifier: Apache-2.0
#pragma once

// A vector sequence's meaning, composed (#537): each step's form's meaning (x86_64/Meanings.def) evaluated in
// order over the values its operands name, through sequenceStepView(), the way the selector's emitter emits
// the steps; a float form's Apply by its numeric kernel (#538). A sequence's composed result is held to its
// operation's meaning by X86_64Sequences.* and X86_64Steps.floatSequencesComputeTheirOperationsMeaning.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/testing/KernelEvaluation.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Meanings.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>

namespace isoline::compiler::x86_64::testing
{

/// What a sequence reads beyond its steps.
struct SequenceInputs
{
    std::array<machine::BitVector, 3> operands {}; ///< Op0 to Op2: a V128's 128 bits, a scalar's 64.
    uint64_t count = 0; ///< A RhsConst32 row's constant second operand (Count, ShiftMatrix, ShiftMask).
    uint64_t fused = 0; ///< A fusion row's immediate (Fused).
};

/// The name of @p form, for a test's messages.
[[nodiscard]] inline std::string_view formName(Mnemonic form) noexcept
{
    return EncodingTable[static_cast<std::size_t>(form)].name;
}

/// @return @p computed with each lane of @p laneBits whose bit of @p mask is clear @p old's: a merging write
/// mask.
[[nodiscard]] constexpr machine::BitVector mergedLanes(machine::BitVector computed,
                                                       machine::BitVector old,
                                                       uint64_t mask,
                                                       unsigned laneBits) noexcept
{
    auto result = computed;
    for (auto const lane: std::views::iota(0U, 128U / laneBits))
    {
        if (((mask >> lane) & 1U) != 0)
            continue;
        auto const low = lane * laneBits;
        auto const bits = laneBits == 64 ? ~uint64_t { 0 } : (uint64_t { 1 } << laneBits) - 1U;
        auto& part = low < 64 ? result.low : result.high;
        auto const& kept = low < 64 ? old.low : old.high;
        part = (part & ~(bits << (low % 64))) | (kept & (bits << (low % 64)));
    }
    return result;
}

/// The value @p row computes in @p encoding on @p inputs: its result slot's after its last step.
/// @param row A sequence of no access and no lane (no Mem, no lane() operand).
/// @param encoding The encoding its selection row emits it in.
/// @param inputs Its operands and constants.
/// @return Its result; a test failure where a step has no view or its form no meaning.
inline machine::BitVector composedResultOf(VectorSequenceRow const& row,
                                           VectorEncoding encoding,
                                           SequenceInputs const& inputs)
{
    auto slots = std::array<machine::BitVector, SequenceRegisterSlots> {};
    for (auto const position: std::views::iota(std::size_t { 0 }, SequenceOperandSlots.size()))
        slots[std::to_underlying(SequenceOperandSlots[position])] = inputs.operands[position];
    auto mask = machine::BitVector { .width = 64 };
    auto const valueOf = [&](SequenceOperand const& operand) -> machine::BitVector& {
        if (operand.slot == SequenceSlot::Mask1)
            return mask;
        REQUIRE(std::to_underlying(operand.slot) < SequenceRegisterSlots);
        return slots[std::to_underlying(operand.slot)];
    };
    for (auto const& step: std::span(row.steps).first(row.count))
    {
        switch (step.kind)
        {
            case SequenceStepKind::Pool:
                valueOf(step.operands[0]) = { .low = step.constant, .high = step.high, .width = 128 };
                continue;
            case SequenceStepKind::ShiftMatrix:
            case SequenceStepKind::ShiftMask: {
                auto const quadword =
                    step.kind == SequenceStepKind::ShiftMatrix
                        ? byteShiftMatrixOf(static_cast<ByteShift>(step.constant), inputs.count)
                        : shiftMaskOf(static_cast<ShiftMask>(step.constant), inputs.count);
                valueOf(step.operands[0]) = { .low = quadword, .high = quadword, .width = 128 };
                continue;
            }
            case SequenceStepKind::Instruction: break;
        }
        auto const view = sequenceStepView(step, encoding);
        INFO("step " << formName(step.form));
        REQUIRE(view.has_value());
        INFO("form " << formName(view->form));
        auto const meaning = meaningOf(view->form);
        REQUIRE(meaning.has_value());
        REQUIRE(meaning->result.has_value());
        auto variables = std::array<machine::BitVector, 32> {};
        auto memory = std::array<uint8_t, 16> {};
        for (auto const position: std::views::iota(std::size_t { 0 }, std::size_t { view->count }))
        {
            auto const& [operand, role] = view->operands[position];
            auto& variable = variables[instructionVariableOf(static_cast<unsigned>(position))];
            switch (operand.slot)
            {
                case SequenceSlot::Immediate:
                    variable = { .low = static_cast<uint64_t>(operand.value), .width = 64 };
                    break;
                case SequenceSlot::Count:
                    variable = { .low = countImmediateOf(operand.value, inputs.count), .width = 64 };
                    break;
                case SequenceSlot::Fused: variable = { .low = inputs.fused, .width = 64 }; break;
                case SequenceSlot::Constant: {
                    // A broadcast of the pool's element to every lane: the form's memory operand reads it at
                    // address 0.
                    auto const element =
                        encodingRow(view->form).evex.broadcast == EvexBroadcast::Bits64 ? 8U : 4U;
                    for (auto const byte: std::views::iota(0U, 16U))
                        memory[byte] = static_cast<uint8_t>(static_cast<uint64_t>(operand.value)
                                                            >> (8U * (byte % element)));
                    variable = { .low = 0, .width = 64 };
                    break;
                }
                case SequenceSlot::Memory:
                case SequenceSlot::Lane: FAIL("a sequence of an access or a lane: no composition"); break;
                default:
                    variable = role == machine::OperandRole::Def ? machine::BitVector { .width = 128 }
                                                                 : valueOf(operand);
                    break;
            }
        }
        auto result =
            machine::testing::evaluateWithKernels(meaning->nodes, *meaning->result, variables, memory);
        REQUIRE(view->written.has_value());
        if (view->mask != Opmask::K0)
        {
            auto const merged = view->operands[0].role == machine::OperandRole::UseDef
                                    ? variables[0]
                                    : valueOf(*view->written);
            // A masked() step merges (a sequence asks no {z}): the unselected lanes keep what the destination
            // held, the source a two-address form's destination starts as, by its EVEX.W's element.
            auto const laneBits = encodingRow(view->form).evex.w == RexW::W1 ? 64U : 32U;
            result = mergedLanes(result, merged, mask.low, laneBits);
        }
        valueOf(*view->written) = result;
    }
    return slots[std::to_underlying(SequenceSlot::Result)];
}

} // namespace isoline::compiler::x86_64::testing
