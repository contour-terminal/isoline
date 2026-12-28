// SPDX-License-Identifier: Apache-2.0
// arm64's shuffle pattern guarantees (#537): each ShufflePatterns.def row's lane-index predicate
// (shuffleGuaranteeOf()) holds exactly where the row matches (matchShuffle()), on every index vector each row
// generates, each insert of every lane, those vectors with one index changed, and random ones.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/ShufflePatterns.hpp>
#include <isoline/compiler/intermediate/testing/SimdMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>

using isoline::compiler::arm64::ShuffleLanes;
using isoline::compiler::arm64::ShufflePatternTable;
using isoline::compiler::arm64::ShuffleShape;
using isoline::compiler::intermediate::testing::splitMix;
using isoline::compiler::machine::BitVector;
using isoline::compiler::machine::evaluate;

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

/// The index vectors every row generates, every insert (each operand, lane written and source lane), a copy
/// of each with one index changed, and random vectors, some of one operand only.
std::vector<ShuffleLanes> shuffleSamples()
{
    auto samples = std::vector<ShuffleLanes> {};
    auto state = uint64_t { 5380 };
    auto const addWithChange = [&](ShuffleLanes const& lanes) {
        samples.push_back(lanes);
        auto changed = lanes;
        changed[splitMix(state) % 16U] = static_cast<uint8_t>(splitMix(state) % 32U);
        samples.push_back(changed);
    };
    for (auto const& row: ShufflePatternTable)
    {
        for (auto const first: { uint8_t { 0 }, uint8_t { 1 } })
            for (auto const second: { uint8_t { 0 }, uint8_t { 1 } })
                for (auto const parameter:
                     std::views::iota(0U, unsigned { isoline::compiler::arm64::detail::parametersOf(row) }))
                    if (auto const lanes = isoline::compiler::arm64::detail::lanesOf(
                            row, first, second, static_cast<uint8_t>(parameter)))
                        addWithChange(*lanes);
        if (row.shape != ShuffleShape::Insert)
            continue;
        auto const size = std::size_t { row.laneBytes };
        for (auto const operand: { 0U, 1U })
            for (auto const written: std::views::iota(std::size_t { 0 }, 16 / size))
                for (auto const source: std::views::iota(std::size_t { 0 }, 32 / size))
                {
                    auto lanes = ShuffleLanes {};
                    for (auto const byte: std::views::iota(0U, 16U))
                        lanes[byte] = static_cast<uint8_t>((16U * operand) + byte);
                    for (auto const byte: std::views::iota(std::size_t { 0 }, size))
                        lanes.at((written * size) + byte) = static_cast<uint8_t>((source * size) + byte);
                    addWithChange(lanes);
                }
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

TEST_CASE("Arm64Selector.shufflePatternGuaranteesHold")
{
    auto const samples = shuffleSamples();
    for (auto const& row: ShufflePatternTable)
    {
        auto const guarantee = isoline::compiler::arm64::shuffleGuaranteeOf(row.pattern);
        CAPTURE(std::to_underlying(row.pattern));
        auto matched = 0U;
        auto failures = 0U;
        for (auto const& lanes: samples)
        {
            auto variables = std::array<BitVector, 1> { indicesOf(lanes) };
            auto const holds =
                evaluate(guarantee.nodes, guarantee.root, variables) == BitVector { .low = 1, .width = 1 };
            auto const matches = isoline::compiler::arm64::matchShuffle(row, lanes).has_value();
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
