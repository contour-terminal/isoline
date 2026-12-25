// SPDX-License-Identifier: Apache-2.0
#pragma once

// What the SIMD meaning tests share (#537): which vector operations are stage 3's integer ones, the vectors
// they are evaluated on (random ones and ones of edge lanes), and the conversions between runtime::V128 and a
// meaning's BitVector.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string_view>
#include <vector>

#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/SimdOperations.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/translation/RelaxedTranslation.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::compiler::intermediate::testing
{

/// @return Whether @p operation is a generated vector operation of stage 3: an integer lane operation, a v128
///         bitwise one, swizzle, or a relaxed integer operator's deterministic row; no float lane operation,
///         and no conversion from or to floats.
[[nodiscard]] constexpr bool isIntegerVectorOperation(Operation operation) noexcept
{
    if (!generatedFromOf(operation).has_value())
        return false;
    auto const text = operationRow(operation).text;
    return !text.starts_with("f32x4.") && !text.starts_with("f64x2.") && !text.contains("_f32")
           && !text.contains("_f64");
}

/// The vector operations of an immediate that stage 3 gives a meaning (Operations.def's hand-written rows).
inline constexpr auto ImmediateVectorOperations = std::to_array(
    { Operation::V128Const, Operation::Shuffle, Operation::ExtractLane, Operation::ReplaceLane });

/// @return The relaxed instruction whose Production operation @p operation is; none for any other.
[[nodiscard]] constexpr std::optional<binary::Opcode> relaxedOpcodeOfProduction(Operation operation) noexcept
{
    for (auto const& row: translation::RelaxedTranslationTable)
        if (row.production == operation)
            return row.opcode;
    return std::nullopt;
}

/// @return @p value as a 128-bit BitVector.
[[nodiscard]] constexpr machine::BitVector bitsOf(runtime::V128 value) noexcept
{
    return machine::BitVector { .low = value.lanes[0], .high = value.lanes[1], .width = 128 };
}

/// @return @p value's 128 bits as a V128.
[[nodiscard]] constexpr runtime::V128 vectorOf(machine::BitVector value) noexcept
{
    return runtime::V128 { .lanes = { value.low, value.high } };
}

/// A deterministic sequence of 64-bit values (SplitMix64).
constexpr uint64_t splitMix(uint64_t& state) noexcept
{
    state += 0x9E37'79B9'7F4A'7C15;
    auto mixed = state;
    mixed = (mixed ^ (mixed >> 30U)) * 0xBF58'476D'1CE4'E5B9;
    mixed = (mixed ^ (mixed >> 27U)) * 0x94D0'49BB'1331'11EB;
    return mixed ^ (mixed >> 31U);
}

/// @p count vectors: the even ones random, the odd ones of edge bytes (0, 1, 0x7F, 0x80, 0xFF), so that every
/// lane width meets its least and greatest values, -1, 0 and their neighbours; the last few all of one edge.
/// @param count How many.
/// @param seed The random sequence's seed.
/// @return The vectors.
inline std::vector<runtime::V128> simdTestVectors(std::size_t count, uint64_t seed)
{
    constexpr auto EdgeBytes = std::to_array<uint64_t>({ 0x00, 0x01, 0x7F, 0x80, 0xFF });
    auto state = seed;
    auto vectors = std::vector<runtime::V128> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
    {
        if (index % 2 == 0)
        {
            vectors.push_back(runtime::V128 { .lanes = { splitMix(state), splitMix(state) } });
            continue;
        }
        auto value = runtime::V128 {};
        for (auto& half: value.lanes)
            for (auto const byte: std::views::iota(0U, 8U))
                half |= EdgeBytes[splitMix(state) % EdgeBytes.size()] << (byte * 8U);
        vectors.push_back(value);
    }
    for (auto const edge: EdgeBytes)
        vectors.push_back(
            runtime::V128 { .lanes = { edge * 0x0101'0101'0101'0101, edge * 0x0101'0101'0101'0101 } });
    return vectors;
}

/// Shift counts of every lane width's edges: 0, 1, the widths and their neighbours, and some past 64.
inline constexpr auto SimdShiftCounts = std::to_array<uint32_t>(
    { 0, 1, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 0xFFFF'FFFF, 0x8000'0007 });

} // namespace isoline::compiler::intermediate::testing
