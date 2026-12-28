// SPDX-License-Identifier: Apache-2.0
// x86-64's shuffle and fusion pattern guarantees (#537). Each ShufflePatterns.def row's lane-index predicate
// (shuffleGuaranteeOf()) holds exactly where the row matches (matchShuffle()), on every index vector each row
// generates, on those vectors with one index changed, and on random ones. The fusions: a rotate pattern's
// counts (guaranteeOf()) are what the selector matches, and under them the rotate's sequence computes the or
// of the shifts; a bitwise tree's vpternlogd immediate (ternaryLogicImmediate()) is its truth table, its
// sequence computing the tree's operations; the dot-accumulate's sequences compute the add of the dot.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/intermediate/testing/OperationMeanings.hpp>
#include <isoline/compiler/intermediate/testing/SimdMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/x86_64/LoweringVector.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/ShufflePatterns.hpp>
#include <isoline/compiler/x86_64/testing/SequenceMeanings.hpp>

using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::operationVariableOf;
using isoline::compiler::intermediate::testing::bitsOf;
using isoline::compiler::intermediate::testing::splitMix;
using isoline::compiler::machine::BitVector;
using isoline::compiler::machine::evaluate;
using isoline::compiler::x86_64::ShuffleLanes;
using isoline::compiler::x86_64::ShufflePatternTable;

namespace
{

/// @return @p lanes as the 128-bit value of their indices, index i in byte i.
BitVector indicesOf(ShuffleLanes const& lanes)
{
    auto value = BitVector { .width = 128 };
    for (auto const byte: std::views::iota(0U, 16U))
        (byte < 8 ? value.low : value.high) |= uint64_t { lanes[byte] } << (8U * (byte % 8U));
    return value;
}

/// The index vectors every row generates (each operand order, each parameter), a copy of each with one index
/// changed, the identity of each operand and random vectors, some of one operand only.
std::vector<ShuffleLanes> shuffleSamples()
{
    auto samples = std::vector<ShuffleLanes> {};
    auto state = uint64_t { 537 };
    for (auto const& row: ShufflePatternTable)
        for (auto const first: { uint8_t { 0 }, uint8_t { 1 } })
            for (auto const second: { uint8_t { 0 }, uint8_t { 1 } })
                for (auto const parameter: std::views::iota(0U, 256U))
                    if (auto const lanes = isoline::compiler::x86_64::detail::lanesOf(
                            row, first, second, static_cast<uint8_t>(parameter)))
                    {
                        samples.push_back(*lanes);
                        auto changed = *lanes;
                        changed[splitMix(state) % 16U] = static_cast<uint8_t>(splitMix(state) % 32U);
                        samples.push_back(changed);
                    }
    for (auto const index: std::views::iota(0U, 2000U))
    {
        auto lanes = ShuffleLanes {};
        auto const operandOnly = index % 3 == 0;
        for (auto& lane: lanes)
            lane = static_cast<uint8_t>(operandOnly ? (splitMix(state) % 16U) + (index % 2 == 0 ? 16U : 0U)
                                                    : splitMix(state) % 32U);
        samples.push_back(lanes);
    }
    return samples;
}

} // namespace

TEST_CASE("X86_64Selector.shufflePatternGuaranteesHold")
{
    auto const samples = shuffleSamples();
    for (auto const& row: ShufflePatternTable)
    {
        auto const guarantee = isoline::compiler::x86_64::shuffleGuaranteeOf(row.pattern);
        CAPTURE(std::to_underlying(row.pattern));
        auto matched = 0U;
        auto failures = 0U;
        for (auto const& lanes: samples)
        {
            auto variables = std::array<BitVector, 1> { indicesOf(lanes) };
            auto const holds =
                evaluate(guarantee.nodes, guarantee.root, variables) == BitVector { .low = 1, .width = 1 };
            auto const matches = isoline::compiler::x86_64::matchShuffle(row, lanes).has_value();
            matched += matches ? 1U : 0U;
            if (holds != matches && failures++ < 3)
            {
                CAPTURE(lanes, holds, matches);
                CHECK(holds == matches);
            }
        }
        CHECK(failures == 0);
        CHECK(matched > 0);
    }
}

TEST_CASE("X86_64Selector.fusionGuaranteesHold")
{
    using isoline::compiler::x86_64::Pattern;
    using isoline::compiler::x86_64::VectorEncoding;
    using isoline::compiler::x86_64::VectorSequence;
    using isoline::compiler::x86_64::testing::composedResultOf;
    auto const vectors = isoline::compiler::intermediate::testing::simdTestVectors(24, 5378);
    auto const meaningOf = [](Operation operation) {
        auto const meaning = isoline::compiler::intermediate::meaningOf(operation);
        REQUIRE(meaning.has_value());
        return *meaning;
    };
    auto const evaluated = [](auto const& meaning, std::array<BitVector, 3> const& operands) {
        auto variables = std::array<BitVector, 64> {};
        for (auto const position: std::views::iota(0U, 3U))
            variables[operationVariableOf(position)] = operands[position];
        return evaluate(meaning.nodes, *meaning.result, variables);
    };

    SECTION("rotates")
    {
        for (auto const& rotate: isoline::compiler::x86_64::VectorRotateTable)
        {
            auto const guarantee = isoline::compiler::x86_64::guaranteeOf(
                rotate.pattern, isoline::compiler::intermediate::Type::V128);
            REQUIRE(guarantee.has_value());
            auto const sequence = rotate.width == 32 ? VectorSequence::RotateLeftWordsAvx512
                                                     : VectorSequence::RotateLeftQuadwordsAvx512;
            auto fused = 0U;
            for (auto const left: std::views::iota(0U, 140U))
                for (auto const right: std::views::iota(0U, 140U))
                {
                    auto counts = std::array<BitVector, 2> { BitVector { .low = left, .width = 32 },
                                                             BitVector { .low = right, .width = 32 } };
                    auto const holds = evaluate(guarantee->nodes, guarantee->root, counts).low == 1;
                    auto const mask = rotate.width - 1U;
                    CHECK(holds == ((left & mask) + (right & mask) == rotate.width));
                    if (!holds || (left + right) % 3 != 0)
                        continue;
                    ++fused;
                    for (auto const& vector: vectors)
                    {
                        auto const x = bitsOf(vector);
                        auto const shifted = evaluated(meaningOf(rotate.shiftLeft),
                                                       { x, BitVector { .low = left, .width = 64 } });
                        auto const back = evaluated(meaningOf(rotate.shiftRight),
                                                    { x, BitVector { .low = right, .width = 64 } });
                        auto const expected = evaluated(meaningOf(Operation::V128Or), { shifted, back });
                        auto const actual =
                            composedResultOf(isoline::compiler::x86_64::vectorSequenceRow(sequence),
                                             VectorEncoding::Evex,
                                             { .operands = { x, x, x }, .count = 0, .fused = left & mask });
                        CHECK(actual == expected);
                    }
                }
            CHECK(fused > 0);
        }
    }

    SECTION("bitwise trees")
    {
        // Random trees of one to four nodes over three leaves, each node's inputs earlier nodes or leaves.
        using isoline::compiler::x86_64::BitwiseInput;
        using isoline::compiler::x86_64::BitwiseInputKind;
        using isoline::compiler::x86_64::BitwiseOperation;
        using isoline::compiler::x86_64::BitwiseTree;
        auto state = uint64_t { 5379 };
        auto const& sequence =
            isoline::compiler::x86_64::vectorSequenceRow(VectorSequence::TernaryLogicAvx512);
        for (auto const sample: std::views::iota(0U, 400U))
        {
            auto tree = BitwiseTree { .count = static_cast<uint8_t>(1U + (sample % 4U)) };
            for (auto const index: std::views::iota(0U, unsigned { tree.count }))
            {
                auto& node = tree.nodes[index];
                node.operation = static_cast<BitwiseOperation>(splitMix(state) % 5U);
                for (auto& input: node.inputs)
                    input = index > 0 && splitMix(state) % 2U == 0
                                ? BitwiseInput { .kind = BitwiseInputKind::Node,
                                                 .index = static_cast<uint8_t>(splitMix(state) % index) }
                                : BitwiseInput { .kind = BitwiseInputKind::Leaf,
                                                 .index = static_cast<uint8_t>(splitMix(state) % 3U) };
            }
            auto const immediate = isoline::compiler::x86_64::ternaryLogicImmediate(tree);
            CAPTURE(sample, immediate);
            for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 4 }))
            {
                auto const leaves = std::array { bitsOf(vectors[index]),
                                                 bitsOf(vectors[index + 5]),
                                                 bitsOf(vectors[index + 11]) };
                // The tree by its operations' meanings.
                auto values = std::array<BitVector, isoline::compiler::x86_64::MaxBitwiseNodes> {};
                for (auto const position: std::views::iota(0U, unsigned { tree.count }))
                {
                    auto const& node = tree.nodes[position];
                    auto const valueOf = [&](BitwiseInput input) {
                        return input.kind == BitwiseInputKind::Leaf ? leaves[input.index]
                                                                    : values[input.index];
                    };
                    auto const& row =
                        isoline::compiler::x86_64::BitwiseOperationTable[std::to_underlying(node.operation)];
                    values[position] = evaluated(
                        meaningOf(row.operation),
                        { valueOf(node.inputs[0]), valueOf(node.inputs[1]), BitVector { .width = 128 } });
                }
                auto const actual = composedResultOf(
                    sequence, VectorEncoding::Evex, { .operands = leaves, .count = 0, .fused = immediate });
                CHECK(actual == values[tree.count - 1U]);
            }
        }
    }

    SECTION("dot-accumulate")
    {
        for (auto const& [sequence, encoding]: std::to_array<std::pair<VectorSequence, VectorEncoding>>({
                 { VectorSequence::DotAccumulateHalfwordsAvxVnni, VectorEncoding::Vex },
                 { VectorSequence::DotAccumulateHalfwordsAvx512Vnni, VectorEncoding::Evex },
             }))
            for (auto const index: std::views::iota(std::size_t { 0 }, vectors.size() - 2))
            {
                auto const operands = std::array { bitsOf(vectors[index]),
                                                   bitsOf(vectors[index + 1]),
                                                   bitsOf(vectors[index + 2]) };
                auto const dot = evaluated(meaningOf(Operation::I32x4DotI16x8S), operands);
                auto const expected = evaluated(meaningOf(Operation::I32x4Add),
                                                { dot, operands[2], BitVector { .width = 128 } });
                CHECK(composedResultOf(isoline::compiler::x86_64::vectorSequenceRow(sequence),
                                       encoding,
                                       { .operands = operands })
                      == expected);
            }
    }
}
