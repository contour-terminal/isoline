// SPDX-License-Identifier: Apache-2.0
// x86-64's integer vector sequences held to their operations' meanings (#537): every selection row of an
// integer SIMD operation that emits a vector sequence, in the encoding it emits it in (legacy SSE, VEX,
// EVEX), each step's form's meaning composed in order (testing/SequenceMeanings.hpp, through
// sequenceStepView()) on 45 vectors, random and of edge lanes; a relaxed production row against the choice
// X64RelaxedChoiceTable names for it.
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

#include <isoline/compiler/intermediate/testing/OperationMeanings.hpp>
#include <isoline/compiler/intermediate/testing/SimdMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/compiler/x86_64/LoweringVector.hpp>
#include <isoline/compiler/x86_64/RelaxedChoices.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/ShufflePatterns.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/StepInterpreter.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>
#include <isoline/compiler/x86_64/testing/SequenceMeanings.hpp>

using isoline::compiler::intermediate::OperandSignature;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::OperationMeaning;
using isoline::compiler::intermediate::operationVariableOf;
using isoline::compiler::intermediate::testing::bitsOf;
using isoline::compiler::machine::BitVector;
using isoline::compiler::x86_64::EmitterKind;
using isoline::compiler::x86_64::Pattern;
using isoline::compiler::x86_64::SelectionRow;
using isoline::compiler::x86_64::VectorSequence;

namespace
{

/// The meaning a sequence row of an integer vector operation computes: its operation's, or a relaxed
/// production row's choice's; none for a row of another operation.
std::optional<OperationMeaning> integerMeaningOf(SelectionRow const& row)
{
    using namespace isoline::compiler::intermediate;
    if (testing::isIntegerVectorOperation(row.root))
        return meaningOf(row.root);
    // A float operator's or a relaxed truncation's:
    // X86_64Steps.floatSequencesComputeTheirOperationsMeaning's.
    auto const name = nameOf(row.root);
    if (!testing::relaxedOpcodeOfProduction(row.root) || name.starts_with("f32") || name.starts_with("f64")
        || name.contains("_f32") || name.contains("_f64"))
        return std::nullopt;
    auto const& choices = isoline::compiler::x86_64::X64RelaxedChoiceTable;
    auto const choice =
        std::ranges::find(choices, row.row, &isoline::compiler::x86_64::RelaxedChoiceOfRow::row);
    if (choice == choices.end())
        return std::nullopt;
    return relaxedMeaningOf(row.root, choice->choice);
}

/// Whether @p pattern is a fusion's (P5b D23), whose sequence computes its pattern, not its root: held by
/// X86_64Selector.fusionGuaranteesHold.
bool isFusion(Pattern pattern)
{
    return pattern == Pattern::BitwiseTree3 || pattern == Pattern::RotateWordsByConstant
           || pattern == Pattern::RotateQuadwordsByConstant || pattern == Pattern::DotAccumulate;
}

} // namespace

TEST_CASE("X86_64Sequences.everyIntegerSequenceHasItsOperationsMeaning")
{
    auto const vectors = isoline::compiler::intermediate::testing::simdTestVectors(40, 5371);
    auto const& counts = isoline::compiler::intermediate::testing::SimdShiftCounts;
    auto rows = 0U;
    auto encodings = std::array<unsigned, 3> {};
    for (auto const& row: isoline::compiler::x86_64::SelectionTable)
    {
        if (row.emitter.kind != EmitterKind::VectorSequence || isFusion(row.pattern))
            continue;
        auto const meaning = integerMeaningOf(row);
        if (!meaning)
            continue;
        CAPTURE(row.name);
        REQUIRE(meaning->result.has_value());
        auto const& sequence =
            isoline::compiler::x86_64::vectorSequenceRow(static_cast<VectorSequence>(row.emitter.parameter));
        auto const signature = isoline::compiler::intermediate::operationRow(row.root).operands;
        auto const resultWidth = meaning->nodes[*meaning->result].width;
        auto failures = 0U;
        auto state = uint64_t { 537 };
        for (auto const index: std::views::iota(std::size_t { 0 }, vectors.size()))
        {
            auto inputs = isoline::compiler::x86_64::testing::SequenceInputs {};
            auto variables = std::array<BitVector, 64> {};
            for (auto const position: std::views::iota(0U, 3U))
                inputs.operands[position] =
                    bitsOf(vectors[(index + (std::size_t { position } * 7)) % vectors.size()]);
            // A scalar operand: an I32's register holds junk above its low half; a shift's count is an edge
            // one.
            auto const junk =
                isoline::compiler::intermediate::testing::splitMix(state) & 0xFFFF'FFFF'0000'0000U;
            if (signature == OperandSignature::V128I32)
            {
                inputs.count = counts[index % counts.size()];
                inputs.operands[1] = BitVector { .low = junk | inputs.count, .width = 64 };
            }
            else if (signature == OperandSignature::I32)
                inputs.operands[0] = BitVector { .low = junk | inputs.operands[0].low, .width = 64 };
            else if (signature == OperandSignature::I64)
                inputs.operands[0].width = 64;
            for (auto const position: std::views::iota(0U, 3U))
                variables[operationVariableOf(position)] = inputs.operands[position];
            auto const expected =
                isoline::compiler::machine::evaluate(meaning->nodes, *meaning->result, variables);
            auto actual =
                isoline::compiler::x86_64::testing::composedResultOf(sequence, row.emitter.encoding, inputs);
            if (resultWidth < 128)
                actual = BitVector { .low = actual.low & ((uint64_t { 1 } << resultWidth) - 1U),
                                     .width = resultWidth };
            if (actual != expected && failures++ < 3)
            {
                CAPTURE(index, inputs.count, actual.low, actual.high, expected.low, expected.high);
                CHECK(actual == expected);
            }
        }
        CHECK(failures == 0);
        ++rows;
        ++encodings[std::to_underlying(row.emitter.encoding)];
    }
    // Every encoding's rows, the integer sequences' rows all: legacy SSE, VEX and EVEX.
    CAPTURE(encodings);
    CHECK(rows > 380);
    CHECK(std::ranges::all_of(encodings, [](unsigned count) { return count > 10; }));
}

TEST_CASE("X86_64Sequences.everyIntegerSequenceFormHasAMeaning")
{
    // Each form a sequence of an integer row emits, in its row's encoding, has a meaning (Meanings.def): what
    // the composition reads. The form's name is reported where one has none.
    auto missing = 0U;
    for (auto const& row: isoline::compiler::x86_64::SelectionTable)
    {
        if (row.emitter.kind != EmitterKind::VectorSequence || !integerMeaningOf(row))
            continue;
        auto const& sequence =
            isoline::compiler::x86_64::vectorSequenceRow(static_cast<VectorSequence>(row.emitter.parameter));
        for (auto const& step: std::span(sequence.steps).first(sequence.count))
        {
            if (step.kind != isoline::compiler::x86_64::SequenceStepKind::Instruction)
                continue;
            auto const view = isoline::compiler::x86_64::sequenceStepView(step, row.emitter.encoding);
            CAPTURE(row.name, isoline::compiler::x86_64::testing::formName(step.form));
            REQUIRE(view.has_value());
            if (!isoline::compiler::x86_64::meaningOf(view->form) && missing++ < 8)
                FAIL_CHECK("no meaning: " << isoline::compiler::x86_64::testing::formName(view->form));
        }
    }
    CHECK(missing == 0);
}

TEST_CASE("X86_64Sequences.sequenceStepViewNamesTheFormsOperands")
{
    // pcmpeqb's legacy form is two-address: its destination starts as its first source, which the view names
    // first (UseDef); its VEX form writes its destination only. A store step defines nothing.
    using namespace isoline::compiler::x86_64;
    using isoline::compiler::machine::OperandRole;
    constexpr auto Step =
        sequences::step(Mnemonic::PcmpeqbRR, { sequences::V0, sequences::Op0, sequences::Op1 });
    constexpr auto Legacy = sequenceStepView(Step, VectorEncoding::Legacy);
    STATIC_REQUIRE(Legacy.has_value());
    STATIC_REQUIRE(Legacy->form == Mnemonic::PcmpeqbRR);
    STATIC_REQUIRE(Legacy->count == 2);
    STATIC_REQUIRE(Legacy->operands[0].operand == sequences::Op0);
    STATIC_REQUIRE(Legacy->operands[0].role == OperandRole::UseDef);
    STATIC_REQUIRE(Legacy->written == sequences::V0);
    constexpr auto Vex = sequenceStepView(Step, VectorEncoding::Vex);
    STATIC_REQUIRE(Vex.has_value());
    STATIC_REQUIRE(Vex->form == Mnemonic::VpcmpeqbRRR);
    STATIC_REQUIRE(Vex->count == 3);
    STATIC_REQUIRE(Vex->operands[0].operand == sequences::V0);
    STATIC_REQUIRE(Vex->operands[0].role == OperandRole::Def);
    STATIC_REQUIRE(Vex->operands[2].operand == sequences::Op1);
    constexpr auto Constant = sequences::splat32(sequences::V1, 7);
    STATIC_REQUIRE_FALSE(sequenceStepView(Constant, VectorEncoding::Legacy).has_value());
    // A step of an operand count its form has not, or of a form its encoding has not, has no view.
    auto newer = Step;
    newer.form = Mnemonic::VpternlogqRRRI;
    CHECK_FALSE(sequenceStepView(newer, VectorEncoding::Vex).has_value());
    auto fewer = Step;
    --fewer.count;
    CHECK_FALSE(sequenceStepView(fewer, VectorEncoding::Legacy).has_value());
}

namespace
{

using isoline::compiler::machine::Fact;
using isoline::compiler::machine::Facts;
using isoline::compiler::machine::Role;
using isoline::compiler::machine::Slot;
using isoline::compiler::machine::Step;
using isoline::compiler::machine::StepKind;
using isoline::compiler::x86_64::ShuffleLanes;

/// The value of StepRows.def's ShuffleWords on @p operands for @p lanes under the instruction's @p facts:
/// each step's form's meaning (Meanings.def) composed in order, its loop run once per word with the word's
/// facts (iterationFactsOf(), as the interpreter runs it), the carry taking the iteration's next register.
BitVector composedShuffleWordsOf(ShuffleLanes const& lanes,
                                 std::array<BitVector, 2> const& operands,
                                 Facts facts)
{
    using isoline::compiler::x86_64::ImmediateTransform;
    using isoline::compiler::x86_64::IterationSource;
    auto const steps = isoline::compiler::x86_64::stepsOf(isoline::compiler::x86_64::StepRowId::ShuffleWords);
    auto immediates = std::array<uint64_t, 16> {};
    std::ranges::copy(lanes, immediates.begin());
    auto slots = std::array<std::optional<BitVector>, isoline::compiler::machine::SlotCount> {};
    slots[std::to_underlying(Slot::Operand0)] = operands[0];
    slots[std::to_underlying(Slot::Operand1)] = operands[1];
    auto const valueOf = [&](Slot slot) {
        auto const& value = slots[std::to_underlying(slot)];
        REQUIRE(value.has_value());
        return *value;
    };
    auto iteration = std::size_t { 0 };
    auto const apply = [&](Step const& step) {
        auto const operandsOfStep = std::span(step.operands).first(step.count);
        if (step.kind == StepKind::Bind)
        {
            slots[std::to_underlying(operandsOfStep[0].slot)] = valueOf(operandsOfStep[1].slot);
            return;
        }
        if (step.kind == StepKind::Derive) // Reserve: a register created early, no value
            return;
        REQUIRE(step.kind == StepKind::Instruction);
        auto const form = static_cast<isoline::compiler::x86_64::Mnemonic>(step.form);
        INFO("form " << isoline::compiler::x86_64::testing::formName(form));
        auto const meaning = isoline::compiler::x86_64::meaningOf(form);
        REQUIRE(meaning.has_value());
        REQUIRE(meaning->result.has_value());
        auto variables = std::array<BitVector, 32> {};
        for (auto const [position, operand]: core::views::enumerate(operandsOfStep))
        {
            auto& variable =
                variables[isoline::compiler::x86_64::instructionVariableOf(static_cast<unsigned>(position))];
            switch (operand.slot)
            {
                case Slot::Immediate:
                    variable = { .low = static_cast<uint64_t>(operand.value), .width = 64 };
                    break;
                case Slot::Iteration: variable = { .low = iteration, .width = 64 }; break;
                case Slot::IterationImmediate: {
                    REQUIRE(static_cast<ImmediateTransform>(operand.b) == ImmediateTransform::WordOfLane);
                    auto const lane =
                        immediates[operand.a + (static_cast<std::size_t>(operand.value) * iteration)];
                    variable = { .low = (lane % 16) / 2, .width = 64 };
                    break;
                }
                default:
                    variable = operand.role == Role::Def ? BitVector { .width = 128 } : valueOf(operand.slot);
                    break;
            }
        }
        slots[std::to_underlying(operandsOfStep[0].slot)] =
            isoline::compiler::machine::evaluate(meaning->nodes, *meaning->result, variables);
    };
    // The steps up to the end of the loop's body, which the loop ran.
    auto bodyEnd = std::size_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, steps.size()))
    {
        auto const& step = steps[index];
        if (index < bodyEnd)
            continue;
        if (step.kind != StepKind::ForEach)
        {
            if (isoline::compiler::machine::appliesUnder(step, facts))
                apply(step);
            continue;
        }
        auto const rest = steps.subspan(index + 1);
        auto const body = rest.first(static_cast<std::size_t>(
            std::ranges::find(rest, StepKind::EndForEach, &Step::kind) - rest.begin()));
        bodyEnd = index + body.size() + 2;
        auto const source = static_cast<IterationSource>(step.form);
        for (auto const each: std::views::iota(0, isoline::compiler::x86_64::iterationCountOf(source)))
        {
            iteration = static_cast<std::size_t>(each);
            auto const wordFacts = facts.unitedWith(
                isoline::compiler::x86_64::iterationFactsOf(source, immediates, facts, iteration));
            slots[std::to_underlying(step.operands[2].slot)] = std::nullopt;
            for (auto const& inner: body)
                if (isoline::compiler::machine::appliesUnder(inner, wordFacts))
                    apply(inner);
            if (auto const next = slots[std::to_underlying(step.operands[2].slot)])
                slots[std::to_underlying(step.operands[1].slot)] = *next;
        }
    }
    return valueOf(Slot::Result);
}

} // namespace

TEST_CASE("X86_64Sequences.shuffleComposesItsOperationsMeaning")
{
    // i8x16.shuffle at every tier (and AVX without SSSE3, whose fallback is VEX's): the cheapest pattern the
    // tier runs, its shape's template made concrete (shuffleSequenceOf()) and composed as every sequence is,
    // or SSE2's fallback (StepRows.def's ShuffleWords) composed step by step through its loop, held to
    // i8x16.shuffle's meaning on 32 vectors for each sampled lane set: each ShufflePatterns.def generator's
    // lanes and random ones (of both operands and of one).
    using isoline::compiler::x86_64::ShufflePatternTable;
    namespace x86 = isoline::compiler::x86_64;
    auto const meaning = isoline::compiler::intermediate::meaningOf(Operation::Shuffle);
    REQUIRE(meaning.has_value());
    REQUIRE(meaning->result.has_value());
    auto samples = std::vector<ShuffleLanes> {};
    for (auto const& row: ShufflePatternTable)
        for (auto const first: { uint8_t { 0 }, uint8_t { 1 } })
            if (auto const lanes = x86::detail::lanesOf(row, first, static_cast<uint8_t>(1U - first), 0x1B))
                samples.push_back(*lanes);
    auto state = uint64_t { 0x537 };
    for (auto const index: std::views::iota(0U, 40U))
    {
        auto lanes = ShuffleLanes {};
        for (auto& lane: lanes)
            lane = static_cast<uint8_t>(isoline::compiler::intermediate::testing::splitMix(state)
                                        % (index % 5 == 0 ? 16U : 32U));
        samples.push_back(lanes);
    }
    auto const vectors = isoline::compiler::intermediate::testing::simdTestVectors(32, 5372);
    auto tiers = std::vector<isoline::compiler::machine::CpuFeatures> {};
    for (auto const& tier: x86::SimdTierTable)
        tiers.push_back(tier.features);
    tiers.push_back(
        isoline::compiler::machine::CpuFeatures {}.with(isoline::compiler::machine::CpuFeature::Avx));
    auto shapes = std::array<unsigned, std::to_underlying(x86::ShuffleShape::Words) + 1U> {};
    auto failures = 0U;
    for (auto const features: tiers)
        for (auto const& lanes: samples)
        {
            auto const match = x86::selectShuffle(lanes, features);
            auto const shape = ShufflePatternTable[std::to_underlying(match.pattern)].shape;
            ++shapes[std::to_underlying(shape)];
            auto const& row = x86::shuffleShapeRow(shape);
            auto const encoding = x86::vectorEncodingFor(features);
            auto facts = Facts {};
            if (x86::shuffleStartOf(lanes) == 1)
                facts = facts.with(Fact::ShuffleStartsSecond);
            if (encoding != x86::VectorEncoding::Legacy)
                facts = facts.with(Fact::VexEncoding);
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
                auto const actual = [&] {
                    if (row.stepRow)
                        return composedShuffleWordsOf(lanes, operands, facts);
                    auto inputs = x86::testing::SequenceInputs {};
                    inputs.operands[0] = operands[0];
                    inputs.operands[1] = operands[1];
                    return x86::testing::composedResultOf(
                        x86::shuffleSequenceOf(row, lanes, match), encoding, inputs);
                }();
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
    // Every shape was composed: each template and the fallback.
    CAPTURE(shapes);
    CHECK(std::ranges::all_of(shapes, [](unsigned count) { return count > 0; }));
}

TEST_CASE("X86_64Sequences.aVexFormOfTheSameShapeIsNoTwoAddressFormsOwn")
{
    // An instruction that writes its first operand over itself takes one operand more as VEX: no assembler
    // may put that form in its place. Every other form with a VEX one keeps its operands.
    using isoline::compiler::x86_64::encodingRow;
    using isoline::compiler::x86_64::isTwoAddress;
    using isoline::compiler::x86_64::Mnemonic;
    using isoline::compiler::x86_64::sameShapeVexFormOf;
    CHECK(sameShapeVexFormOf(Mnemonic::MovapsRR) == Mnemonic::VmovapsRR);
    CHECK(sameShapeVexFormOf(Mnemonic::Mov64RR) == std::nullopt); // no VEX form at all
    for (auto const& row: isoline::compiler::x86_64::VexFormTable)
    {
        INFO("legacy form " << std::to_underlying(row.legacy));
        CHECK(sameShapeVexFormOf(row.legacy).has_value() != isTwoAddress(encodingRow(row.legacy)));
    }
}

TEST_CASE("X86_64Sequences.anOpcodeIsAMnemonicOrAPseudo")
{
    using isoline::compiler::x86_64::MachineOpcodeCount;
    using isoline::compiler::x86_64::MnemonicCount;
    using isoline::compiler::x86_64::mnemonicOf;
    using isoline::compiler::x86_64::pseudoOf;
    for (auto const opcode: std::views::iota(uint16_t { 0 }, static_cast<uint16_t>(MachineOpcodeCount)))
    {
        INFO("opcode " << opcode);
        CHECK(mnemonicOf(opcode).has_value() == (opcode < MnemonicCount));
        CHECK(pseudoOf(opcode).has_value() == (opcode >= MnemonicCount));
    }
    CHECK(pseudoOf(static_cast<uint16_t>(MachineOpcodeCount)) == std::nullopt);
}

TEST_CASE("X86_64Sequences.malformedSequencesAreRefused")
{
    // Every sequence of the table is well formed, and none is once it has no steps or more than a row holds,
    // or its first step has no operand, one too few, or a write mask only an AVX-512 form takes.
    namespace x86 = isoline::compiler::x86_64;
    for (auto const& row: x86::VectorSequenceTable)
    {
        INFO("sequence " << std::to_underlying(row.sequence));
        CHECK(x86::isWellFormed(row));
        auto const refuses = [&row](auto const& breakIt) {
            auto broken = row;
            breakIt(broken);
            return !x86::isWellFormed(broken);
        };
        CHECK(refuses([](auto& broken) { broken.count = 0; }));
        CHECK(refuses([](auto& broken) { broken.count = x86::MaximumSequenceSteps + 1; }));
        CHECK(refuses([](auto& broken) { broken.steps[0].count = 0; }));
        CHECK(refuses([](auto& broken) { --broken.steps[0].count; }));
        if (row.steps[0].kind != x86::SequenceStepKind::Instruction
            || !x86::isVexOrEvexForm(row.steps[0].form))
            CHECK(refuses([](auto& broken) { broken.steps[0].mask = x86::Opmask::K1; }));
    }
}
