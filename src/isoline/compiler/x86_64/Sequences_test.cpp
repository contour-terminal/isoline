// SPDX-License-Identifier: Apache-2.0
// x86-64's integer vector sequences held to their operations' meanings (#537): every selection row of an
// integer SIMD operation that emits a vector sequence, in the encoding it emits it in (legacy SSE, VEX,
// EVEX), each step's form's meaning composed in order (testing/SequenceMeanings.hpp, through
// sequenceStepView()) on 45 vectors, random and of edge lanes; a relaxed production row against the choice
// X64RelaxedChoiceTable names for it.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/intermediate/OperationMeanings.hpp>
#include <isoline/compiler/intermediate/testing/SimdMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/x86_64/RelaxedChoices.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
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
    if (!testing::relaxedOpcodeOfProduction(row.root))
        return std::nullopt;
    auto const& choices = isoline::compiler::x86_64::X64RelaxedChoiceTable;
    auto const choice =
        std::ranges::find(choices, row.row, &isoline::compiler::x86_64::RelaxedChoiceOfRow::row);
    if (choice == choices.end())
        return std::nullopt;
    return relaxedMeaningOf(row.root, choice->choice); // none for a float operator's: stage 4's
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
}
