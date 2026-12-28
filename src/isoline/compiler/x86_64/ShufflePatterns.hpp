// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's ShufflePatternTable (P5b Decision D12): ShufflePatterns.def's rows, each a shape of SSE
// permutation at a lane width, matched against an i8x16.shuffle's sixteen lane indices (each below 32: 0 … 15
// the first operand's bytes, 16 … 31 the second's). A shape is a generator: for a choice of operands and a
// parameter it gives the sixteen indices its instruction computes, and a row matches a shuffle where one
// choice gives the shuffle's; the parameter is read off the shuffle, then checked by the generator. The
// cheapest matching row the target's features run wins, ties going to the earlier one; the SSE2 fallback
// matches every shuffle, so every shuffle selects on every x86-64.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>

namespace isoline::compiler::x86_64
{

/// What a shuffle pattern's instruction computes.
enum class ShuffleShape : uint8_t
{
    Copy,               ///< One operand whole (movaps).
    ShuffleDoublewords, ///< One operand's doublewords in any order (pshufd); the parameter its immediate.
    ShuffleLowWords,    ///< One operand's low four words in any order, its high ones kept (pshuflw).
    ShuffleHighWords,   ///< Its high four words in any order, its low ones kept (pshufhw).
    UnpackLow,          ///< The low halves' lanes interleaved, the first operand's first (punpckl*).
    UnpackHigh,         ///< The high halves' (punpckh*).
    MoveLow,            ///< The first operand with its lane 0 the second's (movss, movsd).
    /// Two doublewords of the first operand, then two of the second (shufps); the parameter its immediate.
    ShuffleSingles,
    /// Sixteen bytes of the two operands' concatenation, the first operand's low, from a byte offset, the
    /// parameter (palignr of the second by the first).
    AlignRight,
    /// Each word from its own position of either operand (pblendw); the parameter the second's words.
    BlendWords,
    TableOne, ///< Any shuffle of one operand's bytes: pshufb by a pool constant.
    TableTwo, ///< Any shuffle: pshufb of each operand by a pool constant (0x80 for the other's), then por.
    /// Any shuffle: vpermi2b of both operands by a pool constant of its indices, which it overwrites (VBMI).
    PermuteTwo,
    Words, ///< Any shuffle, SSE2's: each word through General registers (pextrw, pinsrw).
};

/// The Requires column's spelling.
namespace shuffleRequirements
{
    inline constexpr auto Baseline = machine::CpuFeatures {};                               ///< Every x86-64.
    inline constexpr auto Ssse3 = machine::CpuFeatures {}.with(machine::CpuFeature::Ssse3); ///< SSSE3.
    inline constexpr auto Sse41 = machine::CpuFeatures {}.with(machine::CpuFeature::Sse41); ///< SSE4.1.
    /// AVX-512 F, VL and VBMI: vpermi2b of XMM registers (P5b D23).
    inline constexpr auto Avx512Vbmi = machine::CpuFeatures {}
                                           .with(machine::CpuFeature::Avx512F)
                                           .with(machine::CpuFeature::Avx512Vl)
                                           .with(machine::CpuFeature::Avx512Vbmi);
} // namespace shuffleRequirements

/// A shuffle pattern: one enumerator per row of ShufflePatterns.def, in its order.
enum class ShufflePattern : uint8_t
{
#define ISOLINE_X86_64_SHUFFLE_PATTERN(name, shape, laneBytes, requirement, form, cost) name,
#include <isoline/compiler/x86_64/ShufflePatterns.def>
#undef ISOLINE_X86_64_SHUFFLE_PATTERN
};

/// One row of ShufflePatterns.def.
struct ShufflePatternRow
{
    ShufflePattern pattern;           ///< The row; equal to its index.
    ShuffleShape shape;               ///< What its instruction computes.
    uint8_t laneBytes;                ///< The lane width it permutes in.
    machine::CpuFeatures requirement; ///< The CPU features it needs, all of them.
    Mnemonic form;                    ///< Its instruction's legacy form.
    uint8_t cost;                     ///< About how many instructions it emits.
};

/// Every shuffle pattern, in ShufflePattern order.
inline constexpr auto ShufflePatternTable = std::to_array<ShufflePatternRow>({
#define ISOLINE_X86_64_SHUFFLE_PATTERN(name, shape, laneBytes, requirement, form, cost) \
    { ShufflePattern::name,                                                             \
      ShuffleShape::shape,                                                              \
      laneBytes,                                                                        \
      shuffleRequirements::requirement,                                                 \
      Mnemonic::form,                                                                   \
      cost },
#include <isoline/compiler/x86_64/ShufflePatterns.def>
#undef ISOLINE_X86_64_SHUFFLE_PATTERN
});

/// The last ShufflePattern enumerator.
inline constexpr auto LastShufflePattern = static_cast<ShufflePattern>(ShufflePatternTable.size() - 1);

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, ShufflePatternTable.size()))
            if (static_cast<std::size_t>(ShufflePatternTable[index].pattern) != index)
                return false;
        auto const& last = ShufflePatternTable.back();
        return last.shape == ShuffleShape::Words && last.requirement == machine::CpuFeatures {};
    }(),
    "ShufflePatternTable must hold one row per ShufflePattern, at the index of its enumerator, the SSE2 "
    "fallback last");

/// A shuffle's sixteen lane indices, each below 32.
using ShuffleLanes = std::array<uint8_t, 16>;

/// How a pattern computes a shuffle: its row, its operands (0 the shuffle's first, 1 its second) and its
/// parameter.
struct ShuffleMatch
{
    ShufflePattern pattern = ShufflePattern::Words; ///< The row.
    uint8_t first = 0;                              ///< Its first operand.
    uint8_t second = 1;                             ///< Its second operand.
    uint8_t parameter =
        0; ///< pshufd's, pshuflw's, pshufhw's, shufps's or pblendw's immediate; palignr's offset.

    /// Whether both compute alike.
    [[nodiscard]] constexpr bool operator==(ShuffleMatch const&) const noexcept = default;
};

namespace detail
{
    /// The index of byte @p byte of operand @p operand.
    [[nodiscard]] constexpr uint8_t byteOf(uint8_t operand, std::size_t byte) noexcept
    {
        return static_cast<uint8_t>((static_cast<std::size_t>(operand) * 16U) + byte);
    }

    /// The index lane @p lane of @p size bytes, byte @p byte of it, of operand @p operand is.
    [[nodiscard]] constexpr uint8_t laneByteOf(uint8_t operand,
                                               std::size_t lane,
                                               std::size_t size,
                                               std::size_t byte) noexcept
    {
        return byteOf(operand, (lane * size) + byte);
    }

    /// The source lane result lane @p lane of @p row's shape takes, its operand, for @p first, @p second and
    /// @p parameter; none for a shape no fixed generator describes (the tables, the words).
    [[nodiscard]] constexpr std::optional<std::pair<uint8_t, std::size_t>> sourceOf(
        ShufflePatternRow const& row,
        std::size_t lane,
        uint8_t first,
        uint8_t second,
        uint8_t parameter) noexcept
    {
        auto const count = 16U / row.laneBytes;
        switch (row.shape)
        {
            case ShuffleShape::Copy: return std::pair { first, lane };
            case ShuffleShape::ShuffleDoublewords:
                return std::pair { first, std::size_t { (unsigned { parameter } >> (2U * lane)) & 3U } };
            case ShuffleShape::ShuffleLowWords:
                if (lane >= 4)
                    return std::pair { first, lane };
                return std::pair { first, std::size_t { (unsigned { parameter } >> (2U * lane)) & 3U } };
            case ShuffleShape::ShuffleHighWords:
                if (lane < 4)
                    return std::pair { first, lane };
                return std::pair { first,
                                   4 + std::size_t { (unsigned { parameter } >> (2U * (lane - 4))) & 3U } };
            case ShuffleShape::UnpackLow:
            case ShuffleShape::UnpackHigh: {
                auto const base = row.shape == ShuffleShape::UnpackHigh ? count / 2 : 0;
                return std::pair { lane % 2 == 0 ? first : second, base + (lane / 2) };
            }
            case ShuffleShape::MoveLow: return std::pair { lane == 0 ? second : first, lane };
            case ShuffleShape::ShuffleSingles:
                return std::pair { lane < 2 ? first : second,
                                   std::size_t { (unsigned { parameter } >> (2U * lane)) & 3U } };
            case ShuffleShape::BlendWords:
                return std::pair { ((unsigned { parameter } >> lane) & 1U) != 0 ? second : first, lane };
            default: return std::nullopt;
        }
    }

    /// The indices @p row computes of operands @p first and @p second, parameter @p parameter; none for a
    /// shape no fixed generator describes (the tables, the words).
    [[nodiscard]] constexpr std::optional<ShuffleLanes> lanesOf(ShufflePatternRow const& row,
                                                                uint8_t first,
                                                                uint8_t second,
                                                                uint8_t parameter) noexcept
    {
        auto lanes = ShuffleLanes {};
        if (row.shape == ShuffleShape::AlignRight)
        {
            // palignr of the second (high) by the first (low): bytes parameter … parameter + 15 of the two.
            for (auto const j: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
            {
                auto const at = j + parameter;
                lanes[j] = byteOf(at < 16 ? first : second, at % 16);
            }
            return lanes;
        }
        auto const size = std::size_t { row.laneBytes };
        for (auto const lane: std::views::iota(std::size_t { 0 }, 16 / size))
        {
            auto const source = sourceOf(row, lane, first, second, parameter);
            if (!source)
                return std::nullopt;
            for (auto const byte: std::views::iota(std::size_t { 0 }, size))
                lanes[(lane * size) + byte] = laneByteOf(source->first, source->second, size, byte);
        }
        return lanes;
    }

    /// The lane of @p size bytes @p lanes takes at lane @p lane: the operand's lane its bytes are whole of,
    /// in order; none where they are none.
    [[nodiscard]] constexpr std::optional<std::pair<uint8_t, std::size_t>> wholeLaneAt(
        ShuffleLanes const& lanes, std::size_t lane, std::size_t size) noexcept
    {
        auto const head = lanes[lane * size];
        if (head % size != 0)
            return std::nullopt;
        for (auto const byte: std::views::iota(std::size_t { 1 }, size))
            if (lanes[(lane * size) + byte] != head + byte)
                return std::nullopt;
        return std::pair { static_cast<uint8_t>(head / 16), (head % 16U) / size };
    }

    /// The parameter @p row would compute @p lanes with of operands @p first and @p second, read off the
    /// shuffle (each lane's source, or palignr's offset); lanesOf() then checks it.
    [[nodiscard]] constexpr uint8_t parameterOf(ShufflePatternRow const& row,
                                                ShuffleLanes const& lanes,
                                                uint8_t second) noexcept
    {
        auto const size = std::size_t { row.laneBytes };
        auto parameter = 0U;
        switch (row.shape)
        {
            case ShuffleShape::ShuffleDoublewords:
            case ShuffleShape::ShuffleSingles:
            case ShuffleShape::ShuffleLowWords:
            case ShuffleShape::ShuffleHighWords: {
                auto const offset = row.shape == ShuffleShape::ShuffleHighWords ? std::size_t { 4 } : 0;
                for (auto const lane: std::views::iota(std::size_t { 0 }, std::size_t { 4 }))
                    if (auto const whole = wholeLaneAt(lanes, lane + offset, size))
                        parameter |= static_cast<unsigned>((whole->second - offset) & 3U) << (2U * lane);
            }
            break;
            case ShuffleShape::AlignRight: parameter = lanes[0] % 16U; break;
            case ShuffleShape::BlendWords:
                for (auto const lane: std::views::iota(std::size_t { 0 }, 16 / size))
                    if (lanes[lane * size] / 16U == second)
                        parameter |= 1U << lane;
                break;
            default: break;
        }
        return static_cast<uint8_t>(parameter);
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
        case ShuffleShape::TableOne:
            for (auto const operand: { uint8_t { 0 }, uint8_t { 1 } })
                if (std::ranges::all_of(lanes, [&](uint8_t lane) { return lane / 16 == operand; }))
                    return ShuffleMatch { .pattern = row.pattern, .first = operand, .second = operand };
            return std::nullopt;
        case ShuffleShape::TableTwo:
        case ShuffleShape::PermuteTwo:
        case ShuffleShape::Words: return ShuffleMatch { .pattern = row.pattern, .first = 0, .second = 1 };
        default: break;
    }
    for (auto const first: { uint8_t { 0 }, uint8_t { 1 } })
        for (auto const second: { uint8_t { 0 }, uint8_t { 1 } })
        {
            auto const parameter = detail::parameterOf(row, lanes, second);
            if (row.shape == ShuffleShape::AlignRight && (parameter == 0 || lanes[0] / 16U != first))
                continue;
            if (detail::lanesOf(row, first, second, parameter) == lanes)
                return ShuffleMatch {
                    .pattern = row.pattern, .first = first, .second = second, .parameter = parameter
                };
        }
    return std::nullopt;
}

/// The cheapest pattern of @p table that @p features run and that computes @p lanes, ties going to the
/// earlier row.
/// @param lanes The shuffle's indices, each below 32.
/// @param features The target's CPU features.
/// @param table The patterns: ShufflePatternTable, or a test's.
/// @return Its match; the SSE2 fallback matches every shuffle on every x86-64.
[[nodiscard]] constexpr ShuffleMatch selectShuffle(
    ShuffleLanes const& lanes,
    machine::CpuFeatures features,
    std::span<ShufflePatternRow const> table = ShufflePatternTable) noexcept
{
    // A cost above every row's (each a uint8_t), so the first match always wins it; no optional, whose
    // engaged pair GCC's release optimizer reports as maybe-uninitialized (-Werror=maybe-uninitialized).
    auto best = ShuffleMatch {};
    auto bestCost = unsigned { std::numeric_limits<uint8_t>::max() } + 1U;
    for (auto const& row: table)
    {
        if (!features.containsAll(row.requirement))
            continue;
        if (auto const match = matchShuffle(row, lanes); match && row.cost < bestCost)
        {
            best = *match;
            bestCost = row.cost;
        }
    }
    return best;
}

/// The vpermi2b indices of @p lanes: each lane's index as it is, bit 4 selecting the second operand; two
/// 64-bit halves, the low first.
[[nodiscard]] constexpr std::array<uint64_t, 2> permuteIndicesOf(ShuffleLanes const& lanes) noexcept
{
    auto halves = std::array<uint64_t, 2> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
        halves[index / 8] |= uint64_t { lanes[index] & 31U } << (8U * (index % 8));
    return halves;
}

/// The pshufb indices of @p lanes's bytes of operand @p operand: each lane's byte of it, 0x80 (a zero) for a
/// lane of the other operand; two 64-bit halves, the low first.
[[nodiscard]] constexpr std::array<uint64_t, 2> pshufbIndicesOf(ShuffleLanes const& lanes,
                                                                uint8_t operand) noexcept
{
    auto halves = std::array<uint64_t, 2> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
    {
        auto const byte = lanes[index] / 16U == operand ? uint64_t { lanes[index] % 16U } : uint64_t { 0x80 };
        halves[index / 8] |= byte << (8U * (index % 8));
    }
    return halves;
}

/// The lanes of an i8x16.shuffle's sixteen lane immediates (each below 32).
/// @param immediates Its immediates, at least sixteen.
/// @return Its lanes.
[[nodiscard]] constexpr ShuffleLanes shuffleLanesOf(std::span<uint64_t const> immediates) noexcept
{
    auto lanes = ShuffleLanes {};
    for (auto const position: std::views::iota(std::size_t { 0 }, std::min(lanes.size(), immediates.size())))
        lanes[position] = static_cast<uint8_t>(immediates[position]);
    return lanes;
}

/// The words of a shuffle's result, whose bytes are lanes 2w and 2w + 1: SSE2's fallback
/// (ShuffleShape::Words) makes each in General registers.
inline constexpr auto ShuffleWordCount = std::size_t { 8 };

/// The operand SSE2's fallback starts from, which it copies and inserts every other word into: the one of
/// more of @p lanes's words at their own position, the first on a tie.
/// @return 0 for the shuffle's first operand, 1 for its second.
[[nodiscard]] constexpr uint8_t shuffleStartOf(ShuffleLanes const& lanes) noexcept
{
    auto const inPlace = [&](uint8_t operand) {
        return std::ranges::count_if(
            std::views::iota(std::size_t { 0 }, ShuffleWordCount), [&](std::size_t word) {
                return detail::wholeLaneAt(lanes, word, 2) == std::pair { operand, word };
            });
    };
    return inPlace(1) > inPlace(0) ? uint8_t { 1 } : uint8_t { 0 };
}

/// What holds of word @p word of @p lanes as SSE2's fallback makes it from the start operand @p start
/// (shuffleStartOf()): the facts of the iteration of its ForEach (machine::IterationFacts) that makes it.
/// @return Whether it is in place, whole, each byte odd and each byte the second operand's.
[[nodiscard]] constexpr machine::Facts shuffleWordFactsOf(ShuffleLanes const& lanes,
                                                          uint8_t start,
                                                          std::size_t word) noexcept
{
    using machine::Fact;
    auto facts = machine::Facts {};
    auto const low = lanes[2 * word];
    auto const high = lanes[(2 * word) + 1];
    if (auto const whole = detail::wholeLaneAt(lanes, word, 2))
    {
        facts = facts.with(Fact::WordWhole);
        if (*whole == std::pair { start, word })
            facts = facts.with(Fact::WordInPlace);
    }
    if (low % 2 == 1)
        facts = facts.with(Fact::WordLowOdd);
    if (high % 2 == 1)
        facts = facts.with(Fact::WordHighOdd);
    if (low / 16 == 1)
        facts = facts.with(Fact::WordLowSecond);
    if (high / 16 == 1)
        facts = facts.with(Fact::WordHighSecond);
    return facts;
}

} // namespace isoline::compiler::x86_64
