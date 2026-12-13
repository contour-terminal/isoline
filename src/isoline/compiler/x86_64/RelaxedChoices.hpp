// SPDX-License-Identifier: Apache-2.0
#pragma once

// Which allowed result each x86-64 production row of relaxed SIMD computes (P5b Decision D14): its choice
// index of numerics/RelaxedResults.hpp, per Selection.def row, so per (operator, CpuFeatures) as the selector
// picks the row. Lane 2 runs the reference at the choices of the rows a run's features select,
// X86_64Relaxed.productionRowsMatchTheirChoice holds each row to its choice's kernel at every SimdTierTable
// row, and the policy each tier's rows make is a normative one (checkNormative(): every choice a result of
// the wg-3.0 text, each global parameter at one value).
//
// madd and nmadd are fused (choice 0, R_fmadd 1: vfmadd213ps, and the VectorFusedMultiplyAdd stub below FMA,
// ruled 2026-12-11 on #90). Under AVX, laneselect blends by each mask lane's top bit (choice 1: vpblendvb,
// vblendvps, vblendvpd), and SSE's legacy rows bit by bit (choice 0). With SSSE3, swizzle is pshufb (choice
// 1), q15mulr pmulhrsw (choice 1, 0x8000² 0x8000) and the dot products pmaddubsw, signed by unsigned (choice
// 1); without it, choice 0 through the VectorSwizzle stub, a saturating q15mulr and signed dot products
// (choice 2). The signed truncations are cvttps2dq and cvttpd2dq on every tier (choice 1, NaN and out of
// range 0x80000000); the unsigned ones saturate (choice 0) below AVX-512, whose vcvttps2udq and vcvttpd2udq
// give 0xFFFFFFFF there (choice 1, P5b D23); min and max are minps and maxps of the operands exchanged
// (choice 1: the first operand for a NaN or zeros of both signs). AVX-512 VNNI's dot product sums pmaddubsw's
// saturated pair sums by vpdpwssd, and AVX-VNNI's by its VEX form, choice 1 as SSSE3's (never vpdpbusd's
// unsaturated choice 3: D23's amendment).

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/translation/RelaxedTranslation.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

namespace isoline::compiler::x86_64
{

/// One x86-64 production row of relaxed SIMD and the choice it computes.
struct RelaxedChoiceOfRow
{
    SelectionRowId row; ///< The production row (of a relaxed operator's production operation).
    uint8_t choice;     ///< The choice of RelaxedChoiceTable it computes.
};

/// Every x86-64 production row of relaxed SIMD and its choice, in Selection.def's order.
inline constexpr auto X64RelaxedChoiceTable = [] {
    using enum SelectionRowId;
    return std::to_array<RelaxedChoiceOfRow>({
        { FusedMultiplyAddF32x4Fma, 0 },
        { FusedMultiplyAddF32x4, 0 },
        { FusedNegatedMultiplyAddF32x4Fma, 0 },
        { FusedNegatedMultiplyAddF32x4, 0 },
        { FusedMultiplyAddF64x2Fma, 0 },
        { FusedMultiplyAddF64x2, 0 },
        { FusedNegatedMultiplyAddF64x2Fma, 0 },
        { FusedNegatedMultiplyAddF64x2, 0 },
        { I8x16RelaxedSwizzleProductionAvx, 1 },
        { I8x16RelaxedSwizzleProductionSsse3, 1 },
        { I8x16RelaxedSwizzleProduction, 0 },
        { I32x4RelaxedTruncF32x4SProductionAvx, 1 },
        { I32x4RelaxedTruncF32x4SProduction, 1 },
        { I32x4RelaxedTruncF32x4UProductionAvx512, 1 },
        { I32x4RelaxedTruncF32x4UProductionAvx, 0 },
        { I32x4RelaxedTruncF32x4UProductionSse41, 0 },
        { I32x4RelaxedTruncF32x4UProduction, 0 },
        { I32x4RelaxedTruncF64x2SZeroProductionAvx, 1 },
        { I32x4RelaxedTruncF64x2SZeroProduction, 1 },
        { I32x4RelaxedTruncF64x2UZeroProductionAvx512, 1 },
        { I32x4RelaxedTruncF64x2UZeroProductionAvx, 0 },
        { I32x4RelaxedTruncF64x2UZeroProductionSse41, 0 },
        { I32x4RelaxedTruncF64x2UZeroProduction, 0 },
        { I8x16RelaxedLaneselectProductionAvx, 1 },
        { I8x16RelaxedLaneselectProduction, 0 },
        { I16x8RelaxedLaneselectProductionAvx, 1 },
        { I16x8RelaxedLaneselectProduction, 0 },
        { I32x4RelaxedLaneselectProductionAvx, 1 },
        { I32x4RelaxedLaneselectProduction, 0 },
        { I64x2RelaxedLaneselectProductionAvx, 1 },
        { I64x2RelaxedLaneselectProduction, 0 },
        { F32x4RelaxedMinProductionAvx, 1 },
        { F32x4RelaxedMinProduction, 1 },
        { F32x4RelaxedMaxProductionAvx, 1 },
        { F32x4RelaxedMaxProduction, 1 },
        { F64x2RelaxedMinProductionAvx, 1 },
        { F64x2RelaxedMinProduction, 1 },
        { F64x2RelaxedMaxProductionAvx, 1 },
        { F64x2RelaxedMaxProduction, 1 },
        { I16x8RelaxedQ15mulrSProductionAvx, 1 },
        { I16x8RelaxedQ15mulrSProductionSsse3, 1 },
        { I16x8RelaxedQ15mulrSProduction, 0 },
        { I16x8RelaxedDotI8x16I7x16SProductionAvx, 1 },
        { I16x8RelaxedDotI8x16I7x16SProductionSsse3, 1 },
        { I16x8RelaxedDotI8x16I7x16SProduction, 2 },
        { I32x4RelaxedDotI8x16I7x16AddSProductionAvx512Vnni, 1 },
        { I32x4RelaxedDotI8x16I7x16AddSProductionAvxVnni, 1 },
        { I32x4RelaxedDotI8x16I7x16AddSProductionAvx, 1 },
        { I32x4RelaxedDotI8x16I7x16AddSProductionSsse3, 1 },
        { I32x4RelaxedDotI8x16I7x16AddSProduction, 2 },
    });
}();

/// The relaxed operator whose production operation @p row selects; none for a row of another operation.
[[nodiscard]] constexpr std::optional<binary::Opcode> relaxedOpcodeOf(SelectionRow const& row) noexcept
{
    auto const found = std::ranges::find(
        translation::RelaxedTranslationTable, row.root, &translation::RelaxedTranslationRow::production);
    if (found == translation::RelaxedTranslationTable.end())
        return std::nullopt;
    return found->opcode;
}

/// The production row of relaxed operator @p opcode at @p features: the first of its production operation's
/// rows whose features they have, as the selector takes it (every one matches Any).
[[nodiscard]] constexpr SelectionRow const& productionRowOf(binary::Opcode opcode,
                                                            machine::CpuFeatures features) noexcept
{
    auto const operation = *translation::relaxedOperationOf(opcode, runtime::ExecutionMode::Production);
    auto const& range = RowsByOperation[static_cast<std::size_t>(operation)];
    auto const rows = std::span { SelectionTable }.subspan(range.begin, range.end - range.begin);
    return *std::ranges::find_if(
        rows, [&](SelectionRow const& row) { return features.containsAll(row.requirement); });
}

/// The choice x86-64's production code computes for relaxed operator @p opcode at @p features: its
/// production row's (productionRowOf()) X64RelaxedChoiceTable row's.
[[nodiscard]] constexpr uint8_t x64RelaxedChoiceOf(binary::Opcode opcode,
                                                   machine::CpuFeatures features) noexcept
{
    auto const row = productionRowOf(opcode, features).row;
    return std::ranges::find(X64RelaxedChoiceTable, row, &RelaxedChoiceOfRow::row)->choice;
}

/// What x86-64's production code computes at @p features, for the reference to follow.
/// @param features The target's CPU features (a SimdTierTable row's, say).
/// @return The policy.
[[nodiscard]] constexpr numerics::RelaxedChoicePolicy x64RelaxedPolicy(machine::CpuFeatures features) noexcept
{
    auto policy = numerics::RelaxedChoicePolicy::wasmtimeDeterministic();
    for (auto const& row: translation::RelaxedTranslationTable)
        policy = policy.with(row.opcode, x64RelaxedChoiceOf(row.opcode, features));
    return policy;
}

static_assert(
    [] {
        // One row per production row, in Selection.def's order, none of another operation's.
        auto next = std::size_t { 0 };
        for (auto const& row: SelectionTable)
        {
            if (!relaxedOpcodeOf(row))
                continue;
            if (next == X64RelaxedChoiceTable.size() || X64RelaxedChoiceTable[next].row != row.row)
                return false;
            ++next;
        }
        if (next != X64RelaxedChoiceTable.size())
            return false;
        // Each tier's policy normative, and AVX's alone (a set of no SSSE3 below it) too.
        if (!numerics::checkNormative(
                 x64RelaxedPolicy(machine::CpuFeatures {}.with(machine::CpuFeature::Avx)))
                 .has_value())
            return false;
        return std::ranges::all_of(SimdTierTable, [](SimdTierRow const& tier) {
            return numerics::checkNormative(x64RelaxedPolicy(tier.features)).has_value();
        });
    }(),
    "X64RelaxedChoiceTable must hold one row per relaxed production row, in Selection.def's order, each "
    "tier's policy normative");

} // namespace isoline::compiler::x86_64
