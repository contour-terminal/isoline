// SPDX-License-Identifier: Apache-2.0
// arm64's float rows of instructions composed from their meanings (#538): each selection row of a float
// operation that emits NEON as data (one instruction: the shared Unary, Binary and SwappedBinary rows; its
// steps, StepRows.def), run step by step through Meanings.def's meanings (testing/StepMeanings.hpp's
// composedResultOf(), each Apply by its kernel) on values of the float edge sets, leaves what its operation's
// meaning allows in its result, at the operation's width: equal under NanRule::Exact, accepted by the
// meaning's predicate under AnyNan, and a relaxed row the meaning of the choice arm64 names
// (RelaxedChoices.hpp). A row one of whose forms has no meaning, or that reads what composition is not given
// of its instruction (a constant's immediate, its width's fact, a trap site), is counted, not composed.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/arm64/RelaxedChoices.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/testing/InstructionMeanings.hpp>
#include <isoline/compiler/arm64/testing/StepMeanings.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/testing/OperationMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/testing/FloatMeaning.hpp>
#include <isoline/compiler/machine/testing/KernelEvaluation.hpp>
#include <isoline/compiler/translation/RelaxedTranslation.hpp>
#include <isoline/numerics/RelaxedResults.hpp>

using isoline::compiler::arm64::meaningOf;
using isoline::compiler::arm64::SelectionRow;
using isoline::compiler::arm64::testing::composedResultOf;
using isoline::compiler::arm64::testing::composes;
using isoline::compiler::arm64::testing::formsOf;
using isoline::compiler::arm64::testing::readsTheInstruction;
using isoline::compiler::intermediate::OperandSignature;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::OperationMeaning;
using isoline::compiler::intermediate::operationResultVariable;
using isoline::compiler::intermediate::operationVariableOf;
using isoline::compiler::machine::BitVector;
using isoline::compiler::machine::NanRule;
using isoline::compiler::machine::testing::evaluateWithKernels;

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

/// The integer edge set of a conversion's source.
constexpr auto IntegerEdges = std::to_array<uint64_t>({
    0,
    1,
    ~uint64_t { 0 },
    0x7FFF'FFFF,
    0x8000'0000,
    0xFFFF'FFFF,
    0x0100'0001,
    0xFFFF'FFFF'8000'0000,
    0x8000'0000'0000'0000,
    0x7FFF'FFFF'FFFF'FFFF,
    0x0020'0000'0000'0001,
});

/// What an operand of a float operation holds.
enum class Holds : uint8_t
{
    Single,   ///< An f32 in a register's low bits, junk above.
    Double,   ///< An f64.
    Integer,  ///< An i32 or i64 in a General register.
    Singles,  ///< A v128 of f32 lanes.
    Doubles,  ///< A v128 of f64 lanes.
    Integers, ///< A v128 of i32 lanes.
};

/// What @p operation's operands hold: by its signature, a vector's lanes by its name.
Holds holdsOf(Operation operation)
{
    auto const& row = isoline::compiler::intermediate::operationRow(operation);
    switch (row.operands)
    {
        case OperandSignature::F32:
        case OperandSignature::F32F32: return Holds::Single;
        case OperandSignature::F64:
        case OperandSignature::F64F64: return Holds::Double;
        case OperandSignature::I32:
        case OperandSignature::I64: return Holds::Integer;
        default: break;
    }
    if (row.text.contains("convert") && row.text.contains("i32x4"))
        return Holds::Integers;
    if (row.text.starts_with("f64x2") || row.text.contains("_f64x2"))
        return Holds::Doubles;
    return Holds::Singles;
}

/// A register's value holding @p holds.
BitVector valueOf(Holds holds, uint64_t& state)
{
    auto const pick = [&](auto const& edges) {
        return edges[splitMix(state) % edges.size()];
    };
    switch (holds)
    {
        case Holds::Single:
            return { .low = (splitMix(state) << 32U) | pick(F32Edges),
                     .high = splitMix(state),
                     .width = 128 };
        case Holds::Double: return { .low = pick(F64Edges), .high = splitMix(state), .width = 128 };
        case Holds::Integer: return { .low = pick(IntegerEdges), .width = 64 };
        case Holds::Singles:
            return { .low = pick(F32Edges) | (pick(F32Edges) << 32U),
                     .high = pick(F32Edges) | (pick(F32Edges) << 32U),
                     .width = 128 };
        case Holds::Doubles: return { .low = pick(F64Edges), .high = pick(F64Edges), .width = 128 };
        case Holds::Integers:
            return { .low = (pick(IntegerEdges) & 0xFFFF'FFFFU) | (pick(IntegerEdges) << 32U),
                     .high = (pick(IntegerEdges) & 0xFFFF'FFFFU) | (pick(IntegerEdges) << 32U),
                     .width = 128 };
    }
    return {};
}

/// The meaning @p row's result must satisfy: its operation's, or for a relaxed row the choice arm64 computes.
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
    auto const policy = relaxed->production == row.root
                            ? isoline::compiler::arm64::arm64RelaxedPolicy()
                            : isoline::numerics::RelaxedChoicePolicy::deterministic();
    return isoline::compiler::intermediate::relaxedMeaningOf(row.root, policy.choiceOf(relaxed->opcode));
}

/// @p value at @p width bits.
BitVector narrowed(BitVector value, uint8_t width)
{
    if (width <= 64)
        return { .low = width == 64 ? value.low : value.low & ((uint64_t { 1 } << width) - 1),
                 .width = width };
    return { .low = value.low, .high = value.high, .width = width };
}

/// Whether the composed @p result, at the operation's width, is one @p meaning allows of @p variables.
bool allows(OperationMeaning const& meaning, std::array<BitVector, 64> variables, BitVector result)
{
    auto const expected = evaluateWithKernels(meaning.nodes, *meaning.result, variables);
    auto const atWidth = narrowed(result, expected.width);
    if (meaning.nanRule != NanRule::AnyNan)
        return atWidth == expected;
    variables[operationResultVariable()] = atWidth;
    return evaluateWithKernels(meaning.nodes, *meaning.accepts, variables).low == 1;
}

} // namespace

TEST_CASE("Arm64Steps.floatRowsComputeTheirOperationsMeaning")
{
    auto composed = 0U;
    auto missingMeaning = 0U;
    auto state = uint64_t { 538 };
    for (auto const& row: isoline::compiler::arm64::SelectionTable)
    {
        auto const meaning = meaningOfRow(row);
        auto const holds = holdsOf(row.root);
        auto const text = isoline::compiler::intermediate::nameOf(row.root);
        auto const isFloat = text.starts_with("f32") || text.starts_with("f64") || text.contains("_f32")
                             || text.contains("_f64") || text.starts_with("canonicalize_nan");
        if (!meaning || !meaning->result || !composes(row.emitter.kind) || !isFloat)
            continue;
        if (readsTheInstruction(row))
        {
            ++missingMeaning; // a constant's immediate, a width's fact, a trap: composition is not given them
            continue;
        }
        auto const forms = formsOf(row);
        if (!std::ranges::all_of(forms, [](auto form) { return meaningOf(form).has_value(); }))
        {
            ++missingMeaning;
            continue;
        }
        CAPTURE(row.name);
        ++composed;
        auto failures = 0U;
        for ([[maybe_unused]] auto const sample: std::views::iota(0U, 64U))
        {
            auto operands = std::array<BitVector, 3> {};
            auto variables = std::array<BitVector, 64> {};
            for (auto const position: std::views::iota(0U, 3U))
            {
                operands[position] = valueOf(holds, state);
                variables[operationVariableOf(position)] = operands[position];
            }
            auto const result = composedResultOf(row, operands, 0);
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
    INFO("composed " << composed << ", waiting for a meaning " << missingMeaning);
    CHECK(composed >= 118);
}
