// SPDX-License-Identifier: Apache-2.0
#pragma once

// How translation turns a relaxed SIMD instruction into IR (P5b Decision D14), as data: per instruction, the
// operation Deterministic mode computes and the one Production mode does, so that selection needs no mode
// column. The deterministic operation is SimdOperations.def's row of the instruction's own name, which
// computes the wg-3.0 text's deterministic profile (RelaxedChoicePolicy::deterministic(), every parameter at
// 0), as the interpreters' kernels do. The production operation computes the choice the target's selection
// row names, a normative one of RelaxedResults.hpp (checkNormative()): an operation of its own, which no pass
// folds, since the choice is the target's; for madd and nmadd the fused multiply-add, choice 0 (R_fmadd = 1),
// on every target.

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <utility>

#include <isoline/Features.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/SimdOperations.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

namespace isoline::compiler::translation
{

/// One relaxed SIMD instruction's operations, one per execution mode.
struct RelaxedTranslationRow
{
    binary::Opcode opcode;                 ///< The relaxed instruction.
    intermediate::Operation deterministic; ///< What Deterministic mode computes: the text's profile.
    intermediate::Operation production;    ///< What Production mode computes: a normative choice.
};

/// Every relaxed SIMD instruction, in Opcode order.
inline constexpr auto RelaxedTranslationTable = [] {
    using O = binary::Opcode;
    using I = intermediate::Operation;
    return std::to_array<RelaxedTranslationRow>({
        { O::I8x16RelaxedSwizzle, I::I8x16RelaxedSwizzle, I::I8x16RelaxedSwizzleProduction },
        { O::I32x4RelaxedTruncF32x4S, I::I32x4RelaxedTruncF32x4S, I::I32x4RelaxedTruncF32x4SProduction },
        { O::I32x4RelaxedTruncF32x4U, I::I32x4RelaxedTruncF32x4U, I::I32x4RelaxedTruncF32x4UProduction },
        { O::I32x4RelaxedTruncF64x2SZero,
          I::I32x4RelaxedTruncF64x2SZero,
          I::I32x4RelaxedTruncF64x2SZeroProduction },
        { O::I32x4RelaxedTruncF64x2UZero,
          I::I32x4RelaxedTruncF64x2UZero,
          I::I32x4RelaxedTruncF64x2UZeroProduction },
        { O::F32x4RelaxedMadd, I::F32x4RelaxedMadd, I::FusedMultiplyAddF32x4 },
        { O::F32x4RelaxedNmadd, I::F32x4RelaxedNmadd, I::FusedNegatedMultiplyAddF32x4 },
        { O::F64x2RelaxedMadd, I::F64x2RelaxedMadd, I::FusedMultiplyAddF64x2 },
        { O::F64x2RelaxedNmadd, I::F64x2RelaxedNmadd, I::FusedNegatedMultiplyAddF64x2 },
        { O::I8x16RelaxedLaneselect, I::I8x16RelaxedLaneselect, I::I8x16RelaxedLaneselectProduction },
        { O::I16x8RelaxedLaneselect, I::I16x8RelaxedLaneselect, I::I16x8RelaxedLaneselectProduction },
        { O::I32x4RelaxedLaneselect, I::I32x4RelaxedLaneselect, I::I32x4RelaxedLaneselectProduction },
        { O::I64x2RelaxedLaneselect, I::I64x2RelaxedLaneselect, I::I64x2RelaxedLaneselectProduction },
        { O::F32x4RelaxedMin, I::F32x4RelaxedMin, I::F32x4RelaxedMinProduction },
        { O::F32x4RelaxedMax, I::F32x4RelaxedMax, I::F32x4RelaxedMaxProduction },
        { O::F64x2RelaxedMin, I::F64x2RelaxedMin, I::F64x2RelaxedMinProduction },
        { O::F64x2RelaxedMax, I::F64x2RelaxedMax, I::F64x2RelaxedMaxProduction },
        { O::I16x8RelaxedQ15mulrS, I::I16x8RelaxedQ15mulrS, I::I16x8RelaxedQ15mulrSProduction },
        { O::I16x8RelaxedDotI8x16I7x16S,
          I::I16x8RelaxedDotI8x16I7x16S,
          I::I16x8RelaxedDotI8x16I7x16SProduction },
        { O::I32x4RelaxedDotI8x16I7x16AddS,
          I::I32x4RelaxedDotI8x16I7x16AddS,
          I::I32x4RelaxedDotI8x16I7x16AddSProduction },
    });
}();

static_assert(
    [] {
        // One row per relaxed instruction, in Opcode order; the deterministic operation the instruction's own
        // (intermediate::vectorOperationOf()), the production one another of the same operands and result.
        auto rows = std::size_t { 0 };
        for (auto const& info: binary::OpcodeTable)
        {
            if (info.proposal != Feature::RelaxedSimd)
                continue;
            if (rows == RelaxedTranslationTable.size() || RelaxedTranslationTable[rows].opcode != info.opcode)
                return false;
            auto const& row = RelaxedTranslationTable[rows++];
            auto const& deterministic = intermediate::operationRow(row.deterministic);
            auto const& production = intermediate::operationRow(row.production);
            if (intermediate::vectorOperationOf(info.opcode) != row.deterministic
                || row.production == row.deterministic || production.operands != deterministic.operands
                || production.result != deterministic.result || production.effect != deterministic.effect
                || production.immediates != deterministic.immediates)
                return false;
        }
        return rows == RelaxedTranslationTable.size();
    }(),
    "RelaxedTranslationTable must hold one row per relaxed instruction, in Opcode order, each operation of "
    "its "
    "instruction's signature");

/// The operation relaxed instruction @p opcode is in @p mode.
/// @param opcode Any instruction.
/// @param mode The execution mode compiled for.
/// @return Its RelaxedTranslationTable row's operation of @p mode; none for an instruction that is not
/// relaxed.
[[nodiscard]] constexpr std::optional<intermediate::Operation> relaxedOperationOf(
    binary::Opcode opcode, runtime::ExecutionMode mode) noexcept
{
    auto const found = std::ranges::find(RelaxedTranslationTable, opcode, &RelaxedTranslationRow::opcode);
    if (found == RelaxedTranslationTable.end())
        return std::nullopt;
    return mode == runtime::ExecutionMode::Deterministic ? found->deterministic : found->production;
}

} // namespace isoline::compiler::translation
