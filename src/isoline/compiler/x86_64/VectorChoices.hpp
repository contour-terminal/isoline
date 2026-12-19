// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's vector accesses and lanes (P5b Task 23): which vector sequence (VectorSequences.def) an
// instruction of many shapes takes, as data. A vector load is one of thirteen VectorLoads, a lane's load or
// store one of four widths, an extract one of eight shapes and a replace one of six, and each shape has a
// sequence per tier, some per lane: VectorChoices.def's rows, {operation, shape, lane, tier, sequence}. A
// Selection.def row of an operation names the highest tier its features run (vectorChoice()); the selector
// takes the first row of the instruction's operation and shape whose lane is the instruction's or any lane,
// at that tier or below, and emits its sequence in the function's encoding (vectorEncodingFor()). Adding a
// shape's faster form at a tier is adding a row.

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>

namespace isoline::compiler::x86_64
{

/// The tiers a vector choice is made at, lowest first: what a Selection.def row's features run beyond the
/// one below (SSE2, the baseline; SSSE3's pshufb and movddup; SSE4.1's pinsr*, pextr*, pmovsx*; AVX2's
/// vpbroadcast*).
enum class VectorTier : uint8_t
{
    Sse2,  ///< The baseline.
    Ssse3, ///< SSSE3.
    Sse41, ///< SSE4.1.
    Avx2,  ///< AVX2, under VEX.
};

/// The last VectorTier enumerator.
inline constexpr auto LastVectorTier = VectorTier::Avx2;

/// What an instruction of a VectorChoices.def operation is beyond its operation: a vector load's VectorLoad,
/// a lane access's width, an extract's lane and result, a replace's lane and scalar.
enum class VectorShape : uint8_t
{
    LoadPlain,       ///< v128.load.
    LoadSplat8,      ///< v128.load8_splat.
    LoadSplat16,     ///< v128.load16_splat.
    LoadSplat32,     ///< v128.load32_splat.
    LoadSplat64,     ///< v128.load64_splat.
    LoadZero32,      ///< v128.load32_zero.
    LoadZero64,      ///< v128.load64_zero.
    LoadExtend8x8S,  ///< v128.load8x8_s.
    LoadExtend8x8U,  ///< v128.load8x8_u.
    LoadExtend16x4S, ///< v128.load16x4_s.
    LoadExtend16x4U, ///< v128.load16x4_u.
    LoadExtend32x2S, ///< v128.load32x2_s.
    LoadExtend32x2U, ///< v128.load32x2_u.
    Lane8,           ///< A byte lane's load or store.
    Lane16,          ///< A 16-bit lane's.
    Lane32,          ///< A 32-bit lane's.
    Lane64,          ///< A 64-bit lane's.
    ExtractI8S,      ///< i8x16.extract_lane_s.
    ExtractI8U,      ///< i8x16.extract_lane_u.
    ExtractI16S,     ///< i16x8.extract_lane_s.
    ExtractI16U,     ///< i16x8.extract_lane_u.
    ExtractI32,      ///< i32x4.extract_lane.
    ExtractI64,      ///< i64x2.extract_lane.
    ExtractF32,      ///< f32x4.extract_lane.
    ExtractF64,      ///< f64x2.extract_lane.
    ReplaceI8,       ///< i8x16.replace_lane.
    ReplaceI16,      ///< i16x8.replace_lane.
    ReplaceI32,      ///< i32x4.replace_lane.
    ReplaceI64,      ///< i64x2.replace_lane.
    ReplaceF32,      ///< f32x4.replace_lane.
    ReplaceF64,      ///< f64x2.replace_lane.
};

/// The last VectorShape enumerator.
inline constexpr auto LastVectorShape = VectorShape::ReplaceF64;

/// A VectorChoices.def row's lane column: every lane.
inline constexpr auto AnyLane = uint8_t { 0xFF };

/// One row of VectorChoices.def.
struct VectorChoiceRow
{
    intermediate::Operation operation; ///< The operation it lowers.
    VectorShape shape;                 ///< Of which shape.
    uint8_t lane;                      ///< At which lane; AnyLane for every lane.
    VectorTier tier;                   ///< The tier its sequence needs.
    VectorSequence sequence;           ///< What it emits.
};

/// Every vector choice, VectorChoices.def's rows in its order: by operation and shape, a lane's rows before
/// any lane's, a higher tier's before a lower one's.
inline constexpr auto VectorChoiceTable = std::to_array<VectorChoiceRow>({
#define ISOLINE_X86_64_VECTOR_CHOICE(operation, shape, lane, tier, sequence) \
    { intermediate::Operation::operation,                                    \
      VectorShape::shape,                                                    \
      lane,                                                                  \
      VectorTier::tier,                                                      \
      VectorSequence::sequence },
#include <isoline/compiler/x86_64/VectorChoices.def>
#undef ISOLINE_X86_64_VECTOR_CHOICE
});

/// The row of @p operation's instruction of @p shape at lane @p lane, @p tier's: the first of @p table whose
/// lane is @p lane or any, at @p tier or below.
/// @param table The choices: VectorChoiceTable, or a test's.
/// @return Its row; none where the table has none.
[[nodiscard]] constexpr VectorChoiceRow const* vectorChoiceOf(
    intermediate::Operation operation,
    VectorShape shape,
    uint8_t lane,
    VectorTier tier,
    std::span<VectorChoiceRow const> table = VectorChoiceTable) noexcept
{
    auto const found = std::ranges::find_if(table, [&](VectorChoiceRow const& row) {
        return row.operation == operation && row.shape == shape && (row.lane == AnyLane || row.lane == lane)
               && std::to_underlying(row.tier) <= std::to_underlying(tier);
    });
    return found == table.end() ? nullptr : &*found;
}

/// The shapes of @p operation, each operation's own range of VectorShape; none for an operation of no
/// VectorChoices.def row.
struct VectorShapeRange
{
    intermediate::Operation operation; ///< The operation.
    VectorShape first;                 ///< Its first shape.
    VectorShape last;                  ///< Its last.
};

/// Every operation VectorChoices.def lowers, and its shapes.
inline constexpr auto VectorShapeRanges = std::to_array<VectorShapeRange>({
    { intermediate::Operation::ExtractLane, VectorShape::ExtractI8S, VectorShape::ExtractF64 },
    { intermediate::Operation::ReplaceLane, VectorShape::ReplaceI8, VectorShape::ReplaceF64 },
    { intermediate::Operation::LoadVector, VectorShape::LoadPlain, VectorShape::LoadExtend32x2U },
    { intermediate::Operation::LoadLane, VectorShape::Lane8, VectorShape::Lane64 },
    { intermediate::Operation::StoreLane, VectorShape::Lane8, VectorShape::Lane64 },
});

/// The lanes of an instruction of @p shape: a vector's lanes of its width; one for a vector load.
[[nodiscard]] constexpr uint8_t lanesOf(VectorShape shape) noexcept
{
    switch (shape)
    {
        case VectorShape::Lane8:
        case VectorShape::ExtractI8S:
        case VectorShape::ExtractI8U:
        case VectorShape::ReplaceI8: return 16;
        case VectorShape::Lane16:
        case VectorShape::ExtractI16S:
        case VectorShape::ExtractI16U:
        case VectorShape::ReplaceI16: return 8;
        case VectorShape::Lane32:
        case VectorShape::ExtractI32:
        case VectorShape::ExtractF32:
        case VectorShape::ReplaceI32:
        case VectorShape::ReplaceF32: return 4;
        case VectorShape::Lane64:
        case VectorShape::ExtractI64:
        case VectorShape::ExtractF64:
        case VectorShape::ReplaceI64:
        case VectorShape::ReplaceF64: return 2;
        default: return 1;
    }
}

/// Whether @p table is complete and in order: each row's shape one of its operation's, its lane below the
/// shape's lanes or any; and every shape of every operation, at every lane, has an SSE2 row, so that every
/// tier finds one.
/// @param table The choices: VectorChoiceTable, or a test's.
[[nodiscard]] constexpr bool isVectorChoiceTableComplete(
    std::span<VectorChoiceRow const> table = VectorChoiceTable) noexcept
{
    for (auto const& row: table)
    {
        auto const range = std::ranges::find(VectorShapeRanges, row.operation, &VectorShapeRange::operation);
        if (range == VectorShapeRanges.end() || row.shape < range->first || row.shape > range->last
            || (row.lane != AnyLane && row.lane >= lanesOf(row.shape)))
            return false;
    }
    for (auto const& range: VectorShapeRanges)
        for (auto const shape: std::views::iota(int { std::to_underlying(range.first) },
                                                int { std::to_underlying(range.last) } + 1))
            for (auto const lane: std::views::iota(0, int { lanesOf(static_cast<VectorShape>(shape)) }))
                if (vectorChoiceOf(range.operation,
                                   static_cast<VectorShape>(shape),
                                   static_cast<uint8_t>(lane),
                                   VectorTier::Sse2,
                                   table)
                    == nullptr)
                    return false;
    return true;
}

static_assert(isVectorChoiceTableComplete(),
              "VectorChoiceTable must give every shape of its operations an SSE2 row at every lane");

/// The shape of a vector instruction of @p operation (a VectorShapeRanges operation) of @p immediates, whose
/// scalar operand (a replace's) is of @p scalar.
/// @return Its shape.
[[nodiscard]] constexpr VectorShape vectorShapeOf(intermediate::Operation operation,
                                                  std::span<uint64_t const> immediates,
                                                  intermediate::Type scalar) noexcept
{
    using intermediate::Type;
    // A width of 1, 2, 4 or 8 bytes: the shape after @p bytes's by its power of two.
    auto const widthShape = [](uint64_t size, VectorShape bytes) {
        return static_cast<VectorShape>(std::to_underlying(bytes) + std::countr_zero(size));
    };
    switch (operation)
    {
        case intermediate::Operation::LoadVector:
            return static_cast<VectorShape>(std::to_underlying(VectorShape::LoadPlain) + immediates[2]);
        case intermediate::Operation::LoadLane:
        case intermediate::Operation::StoreLane: return widthShape(immediates[1], VectorShape::Lane8);
        case intermediate::Operation::ExtractLane: {
            auto const type = static_cast<Type>(immediates[3]);
            if (type == Type::F32)
                return VectorShape::ExtractF32;
            if (type == Type::F64)
                return VectorShape::ExtractF64;
            if (type == Type::I64)
                return VectorShape::ExtractI64;
            auto const isSigned =
                static_cast<intermediate::Extension>(immediates[2]) == intermediate::Extension::Sign;
            if (immediates[1] == 4)
                return VectorShape::ExtractI32;
            if (immediates[1] == 2)
                return isSigned ? VectorShape::ExtractI16S : VectorShape::ExtractI16U;
            return isSigned ? VectorShape::ExtractI8S : VectorShape::ExtractI8U;
        }
        default: break;
    }
    // ReplaceLane: its scalar's type, an I32 narrowed to the lane's size.
    if (scalar == Type::F32)
        return VectorShape::ReplaceF32;
    if (scalar == Type::F64)
        return VectorShape::ReplaceF64;
    if (scalar == Type::I64)
        return VectorShape::ReplaceI64;
    return widthShape(immediates[1], VectorShape::ReplaceI8);
}

/// The lane of a vector instruction of @p operation of @p immediates: an extract's or a replace's first
/// immediate, a lane access's third; 0 for a vector load.
[[nodiscard]] constexpr uint8_t vectorLaneOf(intermediate::Operation operation,
                                             std::span<uint64_t const> immediates) noexcept
{
    switch (operation)
    {
        case intermediate::Operation::ExtractLane:
        case intermediate::Operation::ReplaceLane: return static_cast<uint8_t>(immediates[0]);
        case intermediate::Operation::LoadLane:
        case intermediate::Operation::StoreLane: return static_cast<uint8_t>(immediates[2]);
        default: return 0;
    }
}

} // namespace isoline::compiler::x86_64
