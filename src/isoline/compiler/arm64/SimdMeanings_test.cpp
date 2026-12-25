// SPDX-License-Identifier: Apache-2.0
// arm64's integer SIMD rows held to their operations' meanings (#537): every selection row of an integer SIMD
// operation that emits NEON as data (one instruction of its operands, in order or exchanged; a shift by a
// constant count; a vector sequence, VectorSequences.def), each instruction's meaning (Meanings.def) composed
// in order on 45 vectors, random and of edge lanes; a relaxed production row against
// Arm64RelaxedChoiceTable's choice.
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/InstructionMeanings.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/RelaxedChoices.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/StepRows.hpp>
#include <isoline/compiler/arm64/VectorSequences.hpp>
#include <isoline/compiler/intermediate/OperationMeanings.hpp>
#include <isoline/compiler/intermediate/testing/SimdMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>

using isoline::compiler::arm64::EmitterKind;
using isoline::compiler::arm64::Mnemonic;
using isoline::compiler::arm64::SelectionRow;
using isoline::compiler::intermediate::OperandSignature;
using isoline::compiler::intermediate::OperationMeaning;
using isoline::compiler::intermediate::operationVariableOf;
using isoline::compiler::intermediate::testing::bitsOf;
using isoline::compiler::machine::BitVector;
using isoline::compiler::machine::Slot;

namespace
{

/// The meaning a row of an integer vector operation computes: its operation's, or a relaxed production row's
/// choice's; none for a row of another operation.
std::optional<OperationMeaning> integerMeaningOf(SelectionRow const& row)
{
    using namespace isoline::compiler::intermediate;
    if (testing::isIntegerVectorOperation(row.root))
        return meaningOf(row.root);
    auto const opcode = testing::relaxedOpcodeOfProduction(row.root);
    if (!opcode)
        return std::nullopt;
    auto const& choices = isoline::compiler::arm64::Arm64RelaxedChoiceTable;
    auto const choice =
        std::ranges::find(choices, *opcode, &isoline::compiler::arm64::RelaxedChoiceOfRow::opcode);
    return relaxedMeaningOf(row.root, choice->choice); // none for a float operator's: stage 4's
}

/// The registers and NZCV a composition runs on, by machine::Slot.
struct Machine
{
    std::array<BitVector, isoline::compiler::machine::SlotCount> slots {};
    BitVector nzcv { .width = 4 };
};

/// One operand of an instruction a composition runs: a register slot, or a value.
struct RunOperand
{
    Slot slot = Slot::None; ///< Its register slot (ZeroSlot for the zero register); None for a value.
    uint64_t value = 0;     ///< A value's bits.
};

/// Runs @p form over @p operands as its meaning says, writing its destination (operand 0) and NZCV.
void run(Mnemonic form, std::span<RunOperand const> operands, Machine& machine)
{
    auto const meaning = isoline::compiler::arm64::meaningOf(form);
    INFO("form " << isoline::compiler::arm64::encodingRow(form).name);
    REQUIRE(meaning.has_value());
    auto const& encoding = isoline::compiler::arm64::encodingRow(form);
    auto variables = std::array<BitVector, isoline::compiler::arm64::InstructionVariables> {};
    for (auto const [index, operand]: core::views::enumerate(operands))
    {
        auto const position = static_cast<std::size_t>(index);
        auto& variable = variables[isoline::compiler::arm64::operandVariableOf(position)];
        if (operand.slot == Slot::None)
            variable = BitVector { .low = operand.value, .width = 64 };
        else if (operand.slot == isoline::compiler::arm64::ZeroSlot)
            variable = BitVector { .width = 64 };
        else
            variable = position == 0
                               && isoline::compiler::arm64::registerRoleOf(encoding, 0)
                                      != isoline::compiler::machine::OperandRole::UseDef
                           ? BitVector { .width = 128 }
                           : machine.slots[std::to_underlying(operand.slot)];
    }
    variables[isoline::compiler::arm64::FlagsVariable] = machine.nzcv;
    if (meaning->flags)
        machine.nzcv = isoline::compiler::machine::evaluate(meaning->nodes, *meaning->flags, variables);
    if (meaning->result && operands[0].slot != isoline::compiler::arm64::ZeroSlot)
        machine.slots[std::to_underlying(operands[0].slot)] =
            isoline::compiler::machine::evaluate(meaning->nodes, *meaning->result, variables);
}

/// The operand @p operand of a step, its InstructionImmediate of @p constants (each operand's constant), a
/// lane amount masked to @p lanes bits.
RunOperand runOperandOf(isoline::compiler::machine::StepOperand const& operand,
                        std::span<uint64_t const> constants,
                        uint64_t lanes)
{
    using isoline::compiler::arm64::ImmediateSource;
    using isoline::compiler::arm64::ImmediateTransform;
    switch (operand.slot)
    {
        case Slot::Immediate:
        case Slot::Condition: return RunOperand { .value = static_cast<uint64_t>(operand.value) };
        case Slot::InstructionImmediate: {
            REQUIRE(static_cast<ImmediateSource>(operand.value) == ImmediateSource::OperandConstant);
            auto const transform = static_cast<ImmediateTransform>(operand.b);
            return RunOperand { .value = static_cast<uint64_t>(isoline::compiler::arm64::transformedImmediate(
                                    transform,
                                    constants[operand.a],
                                    transform == ImmediateTransform::LaneAmount ? lanes : 32)) };
        }
        default: return RunOperand { .slot = operand.slot };
    }
}

/// What @p row emits on @p operands (and @p count, a constant shift's), each instruction's meaning in order.
BitVector composedResultOf(SelectionRow const& row, std::array<BitVector, 3> const& operands, uint64_t count)
{
    auto machine = Machine {};
    for (auto const position: std::views::iota(std::size_t { 0 }, operands.size()))
        machine.slots[std::to_underlying(Slot::Operand0) + position] = operands[position];
    auto const& emitter = row.emitter;
    auto const constants = std::array<uint64_t, 4> { 0, count, 0, 0 };
    switch (emitter.kind)
    {
        case EmitterKind::SwappedBinary:
            run(emitter.form,
                std::array { RunOperand { .slot = Slot::Result },
                             RunOperand { .slot = Slot::Operand1 },
                             RunOperand { .slot = Slot::Operand0 } },
                machine);
            break;
        case EmitterKind::VectorSequence: {
            // A sequence's slots, by machine::Slot (Res, Op0 … Op2, V0 … V5, G0, G1, the zero register).
            using isoline::compiler::arm64::SequenceSlot;
            auto const slotOf = [](SequenceSlot slot) {
                if (slot == SequenceSlot::Zero)
                    return isoline::compiler::arm64::ZeroSlot;
                if (slot == SequenceSlot::General0 || slot == SequenceSlot::General1)
                    return static_cast<Slot>(std::to_underlying(Slot::General0) + std::to_underlying(slot)
                                             - std::to_underlying(SequenceSlot::General0));
                if (slot >= SequenceSlot::Vector0)
                    return static_cast<Slot>(std::to_underlying(Slot::Vector0) + std::to_underlying(slot)
                                             - std::to_underlying(SequenceSlot::Vector0));
                return static_cast<Slot>(std::to_underlying(slot));
            };
            auto const& sequence = isoline::compiler::arm64::vectorSequenceRow(
                static_cast<isoline::compiler::arm64::VectorSequence>(emitter.parameter));
            for (auto const& step: std::span(sequence.steps).first(sequence.count))
            {
                if (step.kind == isoline::compiler::arm64::SequenceStepKind::Constant)
                {
                    machine.slots[std::to_underlying(slotOf(step.operands[0].slot))] =
                        BitVector { .low = step.constant, .width = 64 };
                    continue;
                }
                auto runOperands = std::vector<RunOperand> {};
                for (auto const& operand: std::span(step.operands).first(step.count))
                    runOperands.push_back(operand.slot == SequenceSlot::Immediate
                                                  || operand.slot == SequenceSlot::Condition
                                              ? RunOperand { .value = static_cast<uint64_t>(operand.value) }
                                              : RunOperand { .slot = slotOf(operand.slot) });
                run(step.form, runOperands, machine);
            }
            break;
        }
        case EmitterKind::Steps: {
            // Each step of the row that applies, a row form's in the selection row's form (#528's E2): a
            // shift's count of 0, modulo its lanes, its alternate's.
            auto const lanes = uint64_t { emitter.lanes };
            auto const facts =
                lanes != 0 && (count & (lanes - 1)) == 0
                    ? isoline::compiler::machine::Facts { isoline::compiler::machine::Fact::CountIsZero }
                    : isoline::compiler::machine::Facts {};
            for (auto const& step: isoline::compiler::arm64::stepRow(
                                       static_cast<isoline::compiler::arm64::StepRowId>(emitter.parameter))
                                       .used())
            {
                if (!isoline::compiler::machine::appliesUnder(step, facts))
                    continue;
                REQUIRE(step.kind == isoline::compiler::machine::StepKind::Instruction);
                auto runOperands = std::vector<RunOperand> {};
                for (auto const& operand: std::span(step.operands).first(step.count))
                    runOperands.push_back(runOperandOf(operand, constants, lanes));
                run(isoline::compiler::arm64::formOf(step, emitter), runOperands, machine);
            }
            break;
        }
        default: FAIL("an emitter of C++"); break;
    }
    return machine.slots[std::to_underlying(Slot::Result)];
}

/// Whether @p kind is data whose instructions compose: the kinds composedResultOf() runs.
bool composes(EmitterKind kind)
{
    return kind == EmitterKind::SwappedBinary || kind == EmitterKind::VectorSequence
           || kind == EmitterKind::Steps;
}

} // namespace

TEST_CASE("Arm64Sequences.everyIntegerSimdRowHasItsOperationsMeaning")
{
    auto const vectors = isoline::compiler::intermediate::testing::simdTestVectors(40, 5374);
    auto const& counts = isoline::compiler::intermediate::testing::SimdShiftCounts;
    auto rows = 0U;
    auto sequences = 0U;
    for (auto const& row: isoline::compiler::arm64::SelectionTable)
    {
        auto const meaning = integerMeaningOf(row);
        if (!meaning || !composes(row.emitter.kind))
            continue;
        CAPTURE(row.name);
        REQUIRE(meaning->result.has_value());
        auto const signature = isoline::compiler::intermediate::operationRow(row.root).operands;
        auto const resultWidth = meaning->nodes[*meaning->result].width;
        auto state = uint64_t { 5375 };
        auto failures = 0U;
        for (auto const index: std::views::iota(std::size_t { 0 }, vectors.size()))
        {
            auto operands = std::array<BitVector, 3> {};
            for (auto const position: std::views::iota(0U, 3U))
                operands[position] = bitsOf(vectors[(index + (position * 7)) % vectors.size()]);
            // A scalar operand: an I32's register holds junk above its low half; a shift's count is an edge
            // one.
            auto const junk =
                isoline::compiler::intermediate::testing::splitMix(state) & 0xFFFF'FFFF'0000'0000U;
            auto count = uint64_t { 0 };
            if (signature == OperandSignature::V128I32)
            {
                count = counts[index % counts.size()];
                operands[1] = BitVector { .low = junk | count, .width = 64 };
            }
            else if (signature == OperandSignature::I32)
                operands[0] = BitVector { .low = junk | operands[0].low, .width = 64 };
            else if (signature == OperandSignature::I64)
                operands[0].width = 64;
            auto variables = std::array<BitVector, 64> {};
            for (auto const position: std::views::iota(0U, 3U))
                variables[operationVariableOf(position)] = operands[position];
            auto const expected =
                isoline::compiler::machine::evaluate(meaning->nodes, *meaning->result, variables);
            auto actual = composedResultOf(row, operands, count);
            if (resultWidth < 128)
                actual = BitVector { .low = actual.low & ((uint64_t { 1 } << resultWidth) - 1U),
                                     .width = resultWidth };
            if (actual != expected && failures++ < 3)
            {
                CAPTURE(index, count, actual.low, actual.high, expected.low, expected.high);
                CHECK(actual == expected);
            }
        }
        CHECK(failures == 0);
        ++rows;
        sequences += row.emitter.kind == EmitterKind::VectorSequence ? 1U : 0U;
    }
    CAPTURE(rows, sequences);
    CHECK(rows > 160);
    CHECK(sequences > 35);
}
