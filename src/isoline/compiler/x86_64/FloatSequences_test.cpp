// SPDX-License-Identifier: Apache-2.0
// x86-64's float vector sequences (VectorSequences.def) composed from their instructions' meanings (#538):
// each selection row of a float operation that names a vector sequence, run step by step through
// Meanings.def's meanings (testing/SequenceMeanings.hpp's composedResultOf(), each Apply by its kernel) on
// vectors of the float edge set, leaves what its operation's meaning allows in its result: equal under
// NanRule::Exact, accepted by the meaning's predicate under AnyNan, and a relaxed row the meaning of the
// choice the target names (RelaxedChoices.hpp). A sequence one of whose forms has no meaning, or that reads
// memory or a lane, is counted, not composed.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/compiler/intermediate/testing/OperationMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/testing/FloatMeaning.hpp>
#include <isoline/compiler/machine/testing/KernelEvaluation.hpp>
#include <isoline/compiler/translation/RelaxedTranslation.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/RelaxedChoices.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>
#include <isoline/compiler/x86_64/testing/Meanings.hpp>
#include <isoline/compiler/x86_64/testing/SequenceMeanings.hpp>
#include <isoline/numerics/RelaxedResults.hpp>

using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::OperationMeaning;
using isoline::compiler::intermediate::operationResultVariable;
using isoline::compiler::intermediate::operationVariableOf;
using isoline::compiler::machine::BitVector;
using isoline::compiler::machine::NanRule;
using isoline::compiler::machine::testing::evaluateWithKernels;
using isoline::compiler::x86_64::EmitterKind;
using isoline::compiler::x86_64::SelectionRow;
using isoline::compiler::x86_64::SequenceSlot;
using isoline::compiler::x86_64::SequenceStep;
using isoline::compiler::x86_64::SequenceStepKind;
using isoline::compiler::x86_64::VectorEncoding;
using isoline::compiler::x86_64::testing::composedResultOf;
using isoline::compiler::x86_64::testing::SequenceInputs;

namespace
{

/// A deterministic sequence of 64-bit values (SplitMix64).
uint64_t splitMix(uint64_t& state)
{
    state += 0x9E37'79B9'7F4A'7C15;
    auto mixed = state;
    mixed = (mixed ^ (mixed >> 30U)) * 0xBF58'476D'1CE4'E5B9;
    mixed = (mixed ^ (mixed >> 27U)) * 0x94D0'49BB'1331'11EB;
    return mixed ^ (mixed >> 31U);
}

/// The f32 edge set: ±0, ±inf, NaNs, subnormals, small values and halves, the extremes, the truncation
/// bounds.
constexpr auto F32Edges = std::to_array<uint64_t>({
    0x0000'0000, 0x8000'0000, 0x7F80'0000, 0xFF80'0000, 0x7FC0'0000, 0xFFC0'0000, 0x7FC0'0001, 0x7F80'0001,
    0xFFA0'0000, 0x0000'0001, 0x8000'0001, 0x007F'FFFF, 0x0080'0000, 0x3F80'0000, 0xBF80'0000, 0x3F00'0000,
    0xBF00'0000, 0x3FC0'0000, 0x4020'0000, 0xC020'0000, 0x7F7F'FFFF, 0xFF7F'FFFF, 0x4F00'0000, 0x4EFF'FFFF,
    0xCF00'0000, 0xCF00'0001, 0x4F80'0000, 0xBF7F'FFFF, 0x4B80'0001,
});

/// The f64 edge set, as F32Edges.
constexpr auto F64Edges = std::to_array<uint64_t>({
    0x0000'0000'0000'0000, 0x8000'0000'0000'0000, 0x7FF0'0000'0000'0000, 0xFFF0'0000'0000'0000,
    0x7FF8'0000'0000'0000, 0xFFF8'0000'0000'0000, 0x7FF8'0000'0000'0001, 0x7FF0'0000'0000'0001,
    0x0000'0000'0000'0001, 0x8000'0000'0000'0001, 0x000F'FFFF'FFFF'FFFF, 0x3FF0'0000'0000'0000,
    0xBFF0'0000'0000'0000, 0x3FE0'0000'0000'0000, 0x4004'0000'0000'0000, 0x7FEF'FFFF'FFFF'FFFF,
    0x41E0'0000'0000'0000, 0xC1E0'0000'0020'0000, 0x41DF'FFFF'FFFF'FFFF, 0x41F0'0000'0000'0000,
    0x43E0'0000'0000'0000, 0xBFEF'FFFF'FFFF'FFFF, 0x4330'0000'0000'0001,
});

/// The integer lanes of a conversion's source.
constexpr auto IntegerEdges = std::to_array<uint64_t>({
    0,
    1,
    0xFFFF'FFFF,
    0x7FFF'FFFF,
    0x8000'0000,
    0x0100'0001,
    0x00FF'FFFF,
    0x8000'0001,
    0xFFFF'FF00,
});

/// What an operation's vector operands hold.
enum class Lanes : uint8_t
{
    Singles,  ///< f32 lanes.
    Doubles,  ///< f64 lanes.
    Integers, ///< i32 lanes.
};

/// The lanes of @p operation's operands, by its name.
Lanes lanesOf(Operation operation)
{
    auto const text = isoline::compiler::intermediate::nameOf(operation);
    if (text.contains("convert") && text.contains("i32x4"))
        return Lanes::Integers;
    if (text.starts_with("f64x2") || text.contains("_f64x2"))
        return Lanes::Doubles;
    return Lanes::Singles;
}

/// A vector of @p lanes from the edge sets.
BitVector vectorOf(Lanes lanes, uint64_t& state)
{
    auto const lane = [&](auto const& edges) {
        return edges[splitMix(state) % edges.size()];
    };
    switch (lanes)
    {
        case Lanes::Doubles: return { .low = lane(F64Edges), .high = lane(F64Edges), .width = 128 };
        case Lanes::Integers:
            return { .low = lane(IntegerEdges) | (lane(IntegerEdges) << 32U),
                     .high = lane(IntegerEdges) | (lane(IntegerEdges) << 32U),
                     .width = 128 };
        case Lanes::Singles: break;
    }
    return { .low = lane(F32Edges) | (lane(F32Edges) << 32U),
             .high = lane(F32Edges) | (lane(F32Edges) << 32U),
             .width = 128 };
}

/// Why a sequence is not composed, or none where it is.
enum class Uncomposed : uint8_t
{
    No,             ///< It is composed.
    MissingMeaning, ///< A form of it has no meaning.
    UncoveredStep,  ///< A step composedResultOf() does not run: one without a view, of memory or of a lane.
};

/// Whether composedResultOf() runs every step of @p steps in @p encoding, each form having a meaning.
Uncomposed coverageOf(std::span<SequenceStep const> steps, VectorEncoding encoding)
{
    for (auto const& step: steps)
    {
        if (step.kind != SequenceStepKind::Instruction)
            continue;
        auto const view = isoline::compiler::x86_64::sequenceStepView(step, encoding);
        if (!view)
            return Uncomposed::UncoveredStep;
        for (auto const& operand: std::span(step.operands).first(step.count))
            if (operand.slot == SequenceSlot::Memory || operand.slot == SequenceSlot::Lane)
                return Uncomposed::UncoveredStep;
        if (!isoline::compiler::x86_64::meaningOf(view->form))
            return Uncomposed::MissingMeaning;
    }
    return Uncomposed::No;
}

/// Whether @p operation is a float one: of float lanes or a float scalar, or converting from or to one. The
/// integer operations' sequences are X86_64Sequences.everyIntegerSequenceHasItsOperationsMeaning's.
bool isFloatOperation(Operation operation)
{
    auto const text = isoline::compiler::intermediate::nameOf(operation);
    return text.starts_with("f32") || text.starts_with("f64") || text.contains("_f32")
           || text.contains("_f64");
}

/// The meaning @p row's result must satisfy: its operation's, or for a relaxed row the choice it computes.
std::optional<OperationMeaning> meaningOfRow(SelectionRow const& row)
{
    if (auto const meaning = isoline::compiler::intermediate::meaningOf(row.root))
        return meaning;
    auto const relaxed =
        std::ranges::find_if(isoline::compiler::translation::RelaxedTranslationTable, [&](auto const& entry) {
            return entry.deterministic == row.root || entry.production == row.root;
        });
    if (relaxed == isoline::compiler::translation::RelaxedTranslationTable.end())
        return std::nullopt;
    auto const production = std::ranges::find(isoline::compiler::x86_64::X64RelaxedChoiceTable,
                                              row.row,
                                              &isoline::compiler::x86_64::RelaxedChoiceOfRow::row);
    auto const choice =
        production != isoline::compiler::x86_64::X64RelaxedChoiceTable.end()
            ? production->choice
            : isoline::numerics::RelaxedChoicePolicy::deterministic().choiceOf(relaxed->opcode);
    return isoline::compiler::intermediate::relaxedMeaningOf(row.root, choice);
}

/// Whether the composed @p result is one @p meaning allows of the operands @p variables.
bool allows(OperationMeaning const& meaning, std::array<BitVector, 64> variables, BitVector result)
{
    auto const expected = evaluateWithKernels(meaning.nodes, *meaning.result, variables);
    if (meaning.nanRule != NanRule::AnyNan)
        return result == expected;
    variables[operationResultVariable()] = result;
    return evaluateWithKernels(meaning.nodes, *meaning.accepts, variables).low == 1;
}

} // namespace

TEST_CASE("X86_64Steps.floatSequencesComputeTheirOperationsMeaning")
{
    auto composed = 0U;
    auto missingMeaning = 0U;
    auto uncovered = 0U;
    auto state = uint64_t { 538 };
    for (auto const& row: isoline::compiler::x86_64::SelectionTable)
    {
        if (row.emitter.kind != EmitterKind::VectorSequence)
            continue;
        auto const meaning = meaningOfRow(row);
        if (!meaning || !meaning->result || !isFloatOperation(row.root))
            continue;
        auto const& sequence = isoline::compiler::x86_64::vectorSequenceRow(
            static_cast<isoline::compiler::x86_64::VectorSequence>(row.emitter.parameter));
        auto const steps = std::span(sequence.steps).first(sequence.count);
        switch (coverageOf(steps, row.emitter.encoding))
        {
            case Uncomposed::MissingMeaning: ++missingMeaning; continue;
            case Uncomposed::UncoveredStep: ++uncovered; continue;
            case Uncomposed::No: break;
        }
        CAPTURE(row.name);
        ++composed;
        auto const lanes = lanesOf(row.root);
        auto failures = 0U;
        for ([[maybe_unused]] auto const sample: std::views::iota(0U, 64U))
        {
            auto inputs = SequenceInputs {};
            auto variables = std::array<BitVector, 64> {};
            for (auto const position: std::views::iota(0U, 3U))
            {
                inputs.operands[position] = vectorOf(lanes, state);
                variables[operationVariableOf(position)] = inputs.operands[position];
            }
            auto const result = composedResultOf(sequence, row.emitter.encoding, inputs);
            if (!allows(*meaning, variables, result) && failures++ < 3)
            {
                CAPTURE(variables[0].low,
                        variables[0].high,
                        variables[1].low,
                        variables[1].high,
                        result.low,
                        result.high);
                CHECK(false);
            }
        }
        CHECK(failures == 0);
    }
    // Every float sequence is composed, or has a form without a meaning or a step of memory or a lane.
    INFO("composed " << composed << ", waiting for a meaning " << missingMeaning << ", uncovered "
                     << uncovered);
    CHECK(composed >= 150);
}
