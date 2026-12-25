// SPDX-License-Identifier: Apache-2.0
// arm64's integer SIMD rows held to their operations' meanings (#537): every selection row of an integer SIMD
// operation that emits NEON as data (its steps, StepRows.def: one instruction of its operands, in order or
// exchanged; a shift by a constant count; a vector sequence), each instruction's meaning (Meanings.def)
// composed in order on 45 vectors, random and of edge lanes; a relaxed production row against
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
    if (!opcode || nameOf(row.root).starts_with("f32") || nameOf(row.root).starts_with("f64"))
        return std::nullopt; // a float operator's: Arm64Steps.floatRowsComputeTheirOperationsMeaning's
    auto const& choices = isoline::compiler::arm64::Arm64RelaxedChoiceTable;
    auto const choice =
        std::ranges::find(choices, *opcode, &isoline::compiler::arm64::RelaxedChoiceOfRow::opcode);
    return relaxedMeaningOf(row.root, choice->choice);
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
        case Slot::Pool: // a row constant
            return RunOperand {
                .value = isoline::compiler::arm64::RowConstantTable[static_cast<std::size_t>(operand.value)]
            };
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
                if (step.kind == isoline::compiler::machine::StepKind::Pseudo)
                {
                    // A constant into a General register (Pseudo::MoveConstant), a row constant's bits.
                    REQUIRE(step.form == std::to_underlying(isoline::compiler::arm64::Pseudo::MoveConstant));
                    machine.slots[std::to_underlying(step.operands[0].slot)] =
                        BitVector { .low = runOperandOf(step.operands[1], constants, lanes).value,
                                    .width = 64 };
                    continue;
                }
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
    return kind == EmitterKind::SwappedBinary || kind == EmitterKind::Steps;
}

/// The lane sets Arm64Sequences.shuffleComposesItsOperationsMeaning samples: each ShufflePatterns.def
/// generator's lanes at both operand orders, an insert of each width, and random lanes of the first operand,
/// of the second and of both, a fifth, a fifth and the rest of 40.
std::vector<isoline::compiler::arm64::ShuffleLanes> shuffleSamples()
{
    namespace arm64 = isoline::compiler::arm64;
    using arm64::ShuffleLanes;
    auto samples = std::vector<ShuffleLanes> {};
    for (auto const& row: arm64::ShufflePatternTable)
        for (auto const first: { uint8_t { 0 }, uint8_t { 1 } })
        {
            auto const parameter = static_cast<uint8_t>(((static_cast<unsigned>(row.pattern) * 5U) + first)
                                                        % arm64::detail::parametersOf(row));
            if (auto const lanes =
                    arm64::detail::lanesOf(row, first, static_cast<uint8_t>(1U - first), parameter))
                samples.push_back(*lanes);
        }
    for (auto const size: { std::size_t { 1 }, std::size_t { 2 }, std::size_t { 4 } })
    {
        // The first operand's lanes but lane 1, the second operand's lane 2.
        auto lanes = ShuffleLanes {};
        for (auto const byte: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
            lanes[byte] = static_cast<uint8_t>(byte);
        for (auto const byte: std::views::iota(std::size_t { 0 }, size))
            lanes[size + byte] = static_cast<uint8_t>(16 + (2 * size) + byte);
        samples.push_back(lanes);
    }
    auto state = uint64_t { 0x537 };
    for (auto const index: std::views::iota(0U, 40U))
    {
        // The first operand's lanes (0 … 15), the second's (16 … 31), or both's (0 … 31).
        auto const base = index % 5 == 1 ? 16U : 0U;
        auto const range = index % 5 >= 2 ? 32U : 16U;
        auto lanes = ShuffleLanes {};
        for (auto& lane: lanes)
            lane = static_cast<uint8_t>(
                base + (isoline::compiler::intermediate::testing::splitMix(state) % range));
        samples.push_back(lanes);
    }
    return samples;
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
                operands[position] =
                    bitsOf(vectors[(index + (std::size_t { position } * 7)) % vectors.size()]);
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
        // A vector sequence: a row of more than one step.
        sequences += row.emitter.kind == EmitterKind::Steps
                             && isoline::compiler::arm64::stepRow(
                                    static_cast<isoline::compiler::arm64::StepRowId>(row.emitter.parameter))
                                        .count
                                    > 1
                         ? 1U
                         : 0U;
    }
    CAPTURE(rows, sequences);
    CHECK(rows > 160);
    CHECK(sequences > 35);
}

TEST_CASE("Arm64Sequences.shuffleComposesItsOperationsMeaning")
{
    // i8x16.shuffle: the cheapest pattern of each sampled lane set (selectShuffle()), its shape's steps
    // (ShuffleShapeTable) in the pattern's form, of the match's operands and immediates
    // (shuffleImmediatesOf(): a table's indices a pool constant), each instruction's meaning composed in
    // order, held to i8x16.shuffle's meaning on 32 vectors per lane set: each ShufflePatterns.def generator's
    // lanes at both operand orders, an insert of each width, and random lanes of both operands and of each
    // one (tbl of one and of two).
    namespace arm64 = isoline::compiler::arm64;
    using arm64::ShufflePatternTable;
    using isoline::compiler::machine::StepKind;
    auto const meaning =
        isoline::compiler::intermediate::meaningOf(isoline::compiler::intermediate::Operation::Shuffle);
    REQUIRE(meaning.has_value());
    REQUIRE(meaning->result.has_value());
    auto const samples = shuffleSamples();
    auto const vectors = isoline::compiler::intermediate::testing::simdTestVectors(32, 5373);
    auto shapes = std::array<unsigned, std::to_underlying(arm64::ShuffleShape::TableTwo) + 1U> {};
    auto failures = 0U;
    for (auto const& lanes: samples)
    {
        auto const match = arm64::selectShuffle(lanes);
        auto const& pattern = ShufflePatternTable[std::to_underlying(match.pattern)];
        ++shapes[std::to_underlying(pattern.shape)];
        auto const steps = arm64::stepRow(arm64::shuffleShapeRow(pattern.shape).stepRow).used();
        auto const immediates = arm64::shuffleImmediatesOf(match, lanes);
        auto const emitter = arm64::Emission { .form = pattern.form };
        auto indices = BitVector { .width = 128 };
        for (auto const byte: std::views::iota(0U, 16U))
            (byte < 8 ? indices.low : indices.high) |= uint64_t { lanes[byte] } << (8U * (byte % 8U));
        for (auto const index: std::views::iota(std::size_t { 0 }, vectors.size()))
        {
            auto const operands =
                std::array { bitsOf(vectors[index]), bitsOf(vectors[(index + 7) % vectors.size()]) };
            auto variables = std::array<BitVector, 64> {};
            variables[operationVariableOf(0)] = operands[0];
            variables[operationVariableOf(1)] = operands[1];
            variables[operationVariableOf(isoline::compiler::intermediate::ImmediateField::ShuffleLane)] =
                indices;
            auto const expected =
                isoline::compiler::machine::evaluate(meaning->nodes, *meaning->result, variables);
            auto machine = Machine {};
            machine.slots[std::to_underlying(Slot::Operand0)] = operands[match.first];
            machine.slots[std::to_underlying(Slot::Operand1)] = operands[match.second];
            machine.slots[std::to_underlying(Slot::Operand2)] = operands[0];
            machine.slots[std::to_underlying(Slot::Operand3)] = operands[1];
            auto const operandOf = [&](isoline::compiler::machine::StepOperand const& operand) {
                if (operand.slot == Slot::InstructionImmediate)
                    return RunOperand { .value = immediates[operand.a] };
                return RunOperand { .slot = operand.slot };
            };
            for (auto const& step: steps)
            {
                if (step.kind == StepKind::Derive)
                    continue; // reserve(): a register made early, which computes nothing
                if (step.kind == StepKind::Pseudo)
                {
                    // The table's indices, a pool constant (Pseudo::LoadVectorConstant): its two words.
                    REQUIRE(step.form == std::to_underlying(arm64::Pseudo::LoadVectorConstant));
                    machine.slots[std::to_underlying(step.operands[0].slot)] =
                        BitVector { .low = operandOf(step.operands[1]).value,
                                    .high = operandOf(step.operands[2]).value,
                                    .width = 128 };
                    continue;
                }
                REQUIRE(step.kind == StepKind::Instruction);
                auto runOperands = std::vector<RunOperand> {};
                for (auto const& operand: std::span(step.operands).first(step.count))
                    runOperands.push_back(operandOf(operand));
                run(arm64::formOf(step, emitter), runOperands, machine);
            }
            auto const actual = machine.slots[std::to_underlying(Slot::Result)];
            if (actual != expected && failures++ < 3)
            {
                CAPTURE(lanes,
                        std::to_underlying(match.pattern),
                        actual.low,
                        actual.high,
                        expected.low,
                        expected.high);
                CHECK(actual == expected);
            }
        }
    }
    CHECK(failures == 0);
    // Every shape was composed.
    for (auto const [shape, count]: core::views::enumerate(shapes))
    {
        CAPTURE(shape);
        CHECK(count > 0);
    }
}
