// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's ShufflePatternTable (P5b Decision D12): ShufflePatterns.def's rows, each a shape of NEON
// permutation at a lane width, matched against an i8x16.shuffle's sixteen lane indices (each below 32: 0 … 15
// the first operand's bytes, 16 … 31 the second's). A shape is a generator: for a choice of operands and a
// parameter it gives the sixteen indices its instruction computes, and a row matches a shuffle where one
// choice gives the shuffle's. The cheapest matching row wins, ties going to the earlier one; tbl matches
// every shuffle, so every shuffle selects.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/StepRows.hpp>

namespace isoline::compiler::arm64
{

/// What a shuffle pattern's instruction computes.
enum class ShuffleShape : uint8_t
{
    Copy,  ///< One operand whole (orr of it with itself).
    Dup,   ///< One lane of one operand in every lane (dup element); the parameter the lane.
    Zip1,  ///< The low halves' lanes interleaved, the first operand's first.
    Zip2,  ///< The high halves' lanes interleaved.
    Uzp1,  ///< The even lanes of both operands, the first's first.
    Uzp2,  ///< The odd lanes.
    Trn1,  ///< The even lanes of the first beside the even lanes of the second.
    Trn2,  ///< The odd lanes alike.
    Ext,   ///< Sixteen bytes of the two operands' concatenation from a byte offset, the parameter (ext).
    Rev16, ///< One operand's lanes reversed within each 16-bit container.
    Rev32, ///< Within each 32-bit container.
    Rev64, ///< Within each 64-bit container.
    /// The first operand with one lane replaced by a lane of either operand (a copy, then ins element); the
    /// parameter the lane written, the source lane and its operand.
    Insert,
    TableOne, ///< Any shuffle of one operand's bytes: tbl of one register, its indices a pool constant.
    TableTwo, ///< Any shuffle: tbl of the pair v30/v31, both operands moved there.
};

/// A shuffle pattern: one enumerator per row of ShufflePatterns.def, in its order.
enum class ShufflePattern : uint8_t
{
#define ISOLINE_ARM64_SHUFFLE_PATTERN(name, shape, laneBytes, form, cost) name,
#include <isoline/compiler/arm64/ShufflePatterns.def>
#undef ISOLINE_ARM64_SHUFFLE_PATTERN
};

/// One row of ShufflePatterns.def.
struct ShufflePatternRow
{
    ShufflePattern pattern; ///< The row; equal to its index.
    ShuffleShape shape;     ///< What its instruction computes.
    uint8_t laneBytes;      ///< The lane width it permutes in.
    Mnemonic form;          ///< Its instruction.
    uint8_t cost;           ///< About how many instructions it emits.
};

/// Every shuffle pattern, in ShufflePattern order.
inline constexpr auto ShufflePatternTable = std::to_array<ShufflePatternRow>({
#define ISOLINE_ARM64_SHUFFLE_PATTERN(name, shape, laneBytes, form, cost) \
    { ShufflePattern::name, ShuffleShape::shape, laneBytes, Mnemonic::form, cost },
#include <isoline/compiler/arm64/ShufflePatterns.def>
#undef ISOLINE_ARM64_SHUFFLE_PATTERN
});

/// The last ShufflePattern enumerator.
inline constexpr auto LastShufflePattern = static_cast<ShufflePattern>(ShufflePatternTable.size() - 1);

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, ShufflePatternTable.size()))
            if (static_cast<std::size_t>(ShufflePatternTable[index].pattern) != index)
                return false;
        return ShufflePatternTable.back().shape == ShuffleShape::TableTwo;
    }(),
    "ShufflePatternTable must hold one row per ShufflePattern, at the index of its enumerator, tbl of two "
    "last");

/// A shuffle's sixteen lane indices, each below 32.
using ShuffleLanes = std::array<uint8_t, 16>;

/// How a pattern computes a shuffle: its row, its operands (0 the shuffle's first, 1 its second) and its
/// parameter.
struct ShuffleMatch
{
    ShufflePattern pattern = ShufflePattern::TableTwo; ///< The row.
    uint8_t first = 0;                                 ///< Its first operand.
    uint8_t second = 1;                                ///< Its second operand (Insert: the source's).
    uint8_t parameter = 0;  ///< Dup's lane, Ext's byte offset, Insert's lane written.
    uint8_t sourceLane = 0; ///< Insert's source lane.
};

namespace detail
{
    /// The byte index of byte @p byte of operand @p operand.
    [[nodiscard]] constexpr uint8_t byteOf(uint8_t operand, std::size_t byte) noexcept
    {
        return static_cast<uint8_t>((static_cast<std::size_t>(operand) * 16U) + byte);
    }

    /// The indices @p row computes of operands @p first and @p second, parameter @p parameter; none for a
    /// shape no fixed generator describes (Insert, the tables).
    [[nodiscard]] constexpr std::optional<ShuffleLanes> lanesOf(ShufflePatternRow const& row,
                                                                uint8_t first,
                                                                uint8_t second,
                                                                uint8_t parameter) noexcept
    {
        auto lanes = ShuffleLanes {};
        auto const size = std::size_t { row.laneBytes };
        auto const count = 16 / size;
        // Byte j of the result is byte (j % size) of lane j / size, which the shape takes from the operand's
        // lane it names.
        for (auto const j: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
        {
            auto const lane = j / size;
            auto const byte = j % size;
            auto operand = first;
            auto source = lane;
            switch (row.shape)
            {
                case ShuffleShape::Copy: break;
                case ShuffleShape::Dup: source = parameter; break;
                case ShuffleShape::Zip1:
                case ShuffleShape::Zip2:
                    operand = lane % 2 == 0 ? first : second;
                    source = (lane / 2) + (row.shape == ShuffleShape::Zip2 ? count / 2 : 0);
                    break;
                case ShuffleShape::Uzp1:
                case ShuffleShape::Uzp2: {
                    auto const at = (2 * lane) + (row.shape == ShuffleShape::Uzp2 ? 1 : 0);
                    operand = at < count ? first : second;
                    source = at % count;
                }
                break;
                case ShuffleShape::Trn1:
                case ShuffleShape::Trn2: {
                    auto const odd = row.shape == ShuffleShape::Trn2 ? 1U : 0U;
                    operand = lane % 2 == 0 ? first : second;
                    source = (lane & ~std::size_t { 1 }) + odd;
                }
                break;
                case ShuffleShape::Ext: {
                    auto const at = j + parameter;
                    lanes[j] = byteOf(at < 16 ? first : second, at % 16);
                    continue;
                }
                case ShuffleShape::Rev16:
                case ShuffleShape::Rev32:
                case ShuffleShape::Rev64: {
                    auto const container = [&] {
                        if (row.shape == ShuffleShape::Rev16)
                            return std::size_t { 2 };
                        if (row.shape == ShuffleShape::Rev32)
                            return std::size_t { 4 };
                        return std::size_t { 8 };
                    }();
                    auto const perContainer = container / size;
                    source =
                        ((lane / perContainer) * perContainer) + (perContainer - 1 - (lane % perContainer));
                }
                break;
                default: return std::nullopt;
            }
            lanes[j] = byteOf(operand, (source * size) + byte);
        }
        return lanes;
    }

    /// How many parameters @p row's shape tries.
    [[nodiscard]] constexpr uint8_t parametersOf(ShufflePatternRow const& row) noexcept
    {
        switch (row.shape)
        {
            case ShuffleShape::Dup: return static_cast<uint8_t>(16 / row.laneBytes);
            case ShuffleShape::Ext: return 16;
            default: return 1;
        }
    }

    /// The match of Insert row @p row: @p lanes the first operand's but for one lane, which another lane of
    /// either operand fills.
    [[nodiscard]] constexpr std::optional<ShuffleMatch> insertOf(ShufflePatternRow const& row,
                                                                 ShuffleLanes const& lanes) noexcept
    {
        auto const size = std::size_t { row.laneBytes };
        auto const count = 16 / size;
        for (auto const first: { uint8_t { 0 }, uint8_t { 1 } })
        {
            // The differing lane, count while there is none; no optional, whose engaged value GCC's release
            // optimizer reports as maybe-uninitialized (-Werror=maybe-uninitialized).
            auto differing = count;
            auto several = false;
            for (auto const lane: std::views::iota(std::size_t { 0 }, count))
                for (auto const byte: std::views::iota(std::size_t { 0 }, size))
                    if (lanes[(lane * size) + byte] != byteOf(first, (lane * size) + byte))
                    {
                        several = several || (differing != count && differing != lane);
                        differing = lane;
                    }
            if (differing == count || several)
                continue;
            // The lane written must be one whole lane of some operand.
            auto const head = lanes[differing * size];
            if (head % size != 0)
                continue;
            auto const whole =
                std::ranges::all_of(std::views::iota(std::size_t { 0 }, size), [&](std::size_t byte) {
                    return lanes[(differing * size) + byte] == head + byte;
                });
            if (!whole)
                continue;
            return ShuffleMatch { .pattern = row.pattern,
                                  .first = first,
                                  .second = static_cast<uint8_t>(head / 16),
                                  .parameter = static_cast<uint8_t>(differing),
                                  .sourceLane = static_cast<uint8_t>((head % 16) / size) };
        }
        return std::nullopt;
    }
} // namespace detail

/// How row @p row computes @p lanes; none where it cannot.
/// @param row A row of ShufflePatternTable.
/// @param lanes The shuffle's indices, each below 32.
/// @return The operands and parameter it computes them with; none when it does not.
[[nodiscard]] constexpr std::optional<ShuffleMatch> matchShuffle(ShufflePatternRow const& row,
                                                                 ShuffleLanes const& lanes) noexcept
{
    switch (row.shape)
    {
        case ShuffleShape::Insert: return detail::insertOf(row, lanes);
        case ShuffleShape::TableOne:
            for (auto const operand: { uint8_t { 0 }, uint8_t { 1 } })
                if (std::ranges::all_of(lanes, [&](uint8_t lane) { return lane / 16 == operand; }))
                    return ShuffleMatch { .pattern = row.pattern, .first = operand, .second = operand };
            return std::nullopt;
        case ShuffleShape::TableTwo: return ShuffleMatch { .pattern = row.pattern, .first = 0, .second = 1 };
        default: break;
    }
    for (auto const first: { uint8_t { 0 }, uint8_t { 1 } })
        for (auto const second: { uint8_t { 0 }, uint8_t { 1 } })
            for (auto const parameter: std::views::iota(uint8_t { 0 }, detail::parametersOf(row)))
                if (detail::lanesOf(row, first, second, parameter) == lanes)
                    return ShuffleMatch {
                        .pattern = row.pattern, .first = first, .second = second, .parameter = parameter
                    };
    return std::nullopt;
}

/// The cheapest pattern of @p table that computes @p lanes, ties going to the earlier row.
/// @param lanes The shuffle's indices, each below 32.
/// @param table The patterns: ShufflePatternTable, or a test's.
/// @return Its match; tbl of two registers matches every shuffle.
[[nodiscard]] constexpr ShuffleMatch selectShuffle(
    ShuffleLanes const& lanes, std::span<ShufflePatternRow const> table = ShufflePatternTable) noexcept
{
    constexpr auto Unmatched = uint32_t { 256 }; // above every row's cost
    auto best = ShuffleMatch {};
    auto cost = Unmatched;
    for (auto const& row: table)
        if (auto const match = matchShuffle(row, lanes); match && row.cost < cost)
        {
            best = *match;
            cost = row.cost;
        }
    return best;
}

/// The indices a shape's tbl reads from a pool constant: none, or each lane less the first byte index of the
/// table it reads.
enum class ShuffleIndices : uint8_t
{
    None,    ///< No table: the shape's instruction computes its lanes itself.
    OfFirst, ///< tbl of one register: each lane less its operand's first byte index (16 for the second).
    OfBoth,  ///< tbl of two registers: each lane as it is, 0 … 31 across the pair.
};

/// How a shape is emitted (#537): the row of StepRows.def of its instructions, and the indices it reads.
struct ShuffleShapeRow
{
    ShuffleShape shape;     ///< The shape; equal to its index.
    StepRowId stepRow;      ///< Its steps, in the pattern's form (the row form).
    ShuffleIndices indices; ///< Its table's indices, immediates 2 and 3 (shuffleImmediatesOf()).
};

/// Every shape's emission, in ShuffleShape order.
inline constexpr auto ShuffleShapeTable = std::to_array<ShuffleShapeRow>({
    { ShuffleShape::Copy, StepRowId::ShuffleCopy, ShuffleIndices::None },
    { ShuffleShape::Dup, StepRowId::ShuffleDup, ShuffleIndices::None },
    { ShuffleShape::Zip1, StepRowId::ShufflePair, ShuffleIndices::None },
    { ShuffleShape::Zip2, StepRowId::ShufflePair, ShuffleIndices::None },
    { ShuffleShape::Uzp1, StepRowId::ShufflePair, ShuffleIndices::None },
    { ShuffleShape::Uzp2, StepRowId::ShufflePair, ShuffleIndices::None },
    { ShuffleShape::Trn1, StepRowId::ShufflePair, ShuffleIndices::None },
    { ShuffleShape::Trn2, StepRowId::ShufflePair, ShuffleIndices::None },
    { ShuffleShape::Ext, StepRowId::ShuffleExt, ShuffleIndices::None },
    { ShuffleShape::Rev16, StepRowId::ShuffleReverse, ShuffleIndices::None },
    { ShuffleShape::Rev32, StepRowId::ShuffleReverse, ShuffleIndices::None },
    { ShuffleShape::Rev64, StepRowId::ShuffleReverse, ShuffleIndices::None },
    { ShuffleShape::Insert, StepRowId::ShuffleInsert, ShuffleIndices::None },
    { ShuffleShape::TableOne, StepRowId::ShuffleTableOne, ShuffleIndices::OfFirst },
    { ShuffleShape::TableTwo, StepRowId::ShuffleTableTwo, ShuffleIndices::OfBoth },
});

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, ShuffleShapeTable.size()))
            if (static_cast<std::size_t>(ShuffleShapeTable[index].shape) != index)
                return false;
        return ShuffleShapeTable.back().shape == ShuffleShape::TableTwo;
    }(),
    "ShuffleShapeTable must hold one row per ShuffleShape, at the index of its enumerator");

/// The emission of @p shape.
/// @return Its ShuffleShapeTable row.
[[nodiscard]] constexpr ShuffleShapeRow const& shuffleShapeRow(ShuffleShape shape) noexcept
{
    return ShuffleShapeTable[std::to_underlying(shape)];
}

/// The immediates of a shuffle's step row (ShuffleShapeTable) for @p match of @p lanes: 0 its parameter, 1 an
/// insert's source lane, 2 and 3 its table's indices (ShuffleIndices), the low and the high doubleword, byte
/// i lane i; zero where its shape reads no table.
/// @param match The match selectShuffle() chose.
/// @param lanes The shuffle's indices, each below 32.
/// @return The four immediates.
[[nodiscard]] constexpr std::array<uint64_t, 4> shuffleImmediatesOf(ShuffleMatch const& match,
                                                                    ShuffleLanes const& lanes) noexcept
{
    auto immediates = std::array<uint64_t, 4> { match.parameter, match.sourceLane, 0, 0 };
    auto const indices =
        shuffleShapeRow(ShufflePatternTable[std::to_underlying(match.pattern)].shape).indices;
    if (indices == ShuffleIndices::None)
        return immediates;
    auto const less =
        indices == ShuffleIndices::OfFirst ? static_cast<uint8_t>(match.first * 16) : uint8_t { 0 };
    for (auto const position: std::views::iota(std::size_t { 0 }, lanes.size()))
        immediates[2 + (position / 8)] |=
            uint64_t { static_cast<uint8_t>(lanes[position] - less) } << (8 * (position % 8));
    return immediates;
}

} // namespace isoline::compiler::arm64
