// SPDX-License-Identifier: Apache-2.0
#pragma once

// Which allowed result each arm64 production row of relaxed SIMD computes (P5b Decision D14): its choice
// index of numerics/RelaxedResults.hpp, per relaxed operator. Lane 2 runs the reference at these choices for
// arm64 code, Arm64Relaxed.productionRowsMatchTheirChoice holds each production row to its choice's kernel,
// and the policy they make is a normative one (checkNormative(): every choice a result of the wg-3.0 text,
// each global parameter at one value).
//
// madd and nmadd are fused (choice 0, R_fmadd 1: fmla, fmls), as on every target (ruled 2026-12-11 on #90);
// the dot products saturate each pair sum, signed by signed (choice 2, R_idot 0: sqadd of the products);
// every other row computes choice 0, the text's deterministic profile, as NEON does it natively (tbl's
// out-of-range 0, fcvtzs's saturation, bsl, fmin and fmax, sqrdmulh's saturation).

#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>

#include <isoline/binary/Opcode.hpp>
#include <isoline/numerics/RelaxedResults.hpp>

namespace isoline::compiler::arm64
{

/// One relaxed operator's arm64 production row and the choice it computes.
struct RelaxedChoiceOfRow
{
    binary::Opcode opcode; ///< The relaxed operator.
    uint8_t choice;        ///< The choice of RelaxedChoiceTable its production row computes.
};

/// Every relaxed operator's arm64 production choice, in opcode order.
inline constexpr auto Arm64RelaxedChoiceTable = std::to_array<RelaxedChoiceOfRow>({
    { binary::Opcode::I8x16RelaxedSwizzle, 0 },
    { binary::Opcode::I32x4RelaxedTruncF32x4S, 0 },
    { binary::Opcode::I32x4RelaxedTruncF32x4U, 0 },
    { binary::Opcode::I32x4RelaxedTruncF64x2SZero, 0 },
    { binary::Opcode::I32x4RelaxedTruncF64x2UZero, 0 },
    { binary::Opcode::F32x4RelaxedMadd, 0 },
    { binary::Opcode::F32x4RelaxedNmadd, 0 },
    { binary::Opcode::F64x2RelaxedMadd, 0 },
    { binary::Opcode::F64x2RelaxedNmadd, 0 },
    { binary::Opcode::I8x16RelaxedLaneselect, 0 },
    { binary::Opcode::I16x8RelaxedLaneselect, 0 },
    { binary::Opcode::I32x4RelaxedLaneselect, 0 },
    { binary::Opcode::I64x2RelaxedLaneselect, 0 },
    { binary::Opcode::F32x4RelaxedMin, 0 },
    { binary::Opcode::F32x4RelaxedMax, 0 },
    { binary::Opcode::F64x2RelaxedMin, 0 },
    { binary::Opcode::F64x2RelaxedMax, 0 },
    { binary::Opcode::I16x8RelaxedQ15mulrS, 0 },
    { binary::Opcode::I16x8RelaxedDotI8x16I7x16S, 2 },
    { binary::Opcode::I32x4RelaxedDotI8x16I7x16AddS, 2 },
});

/// The policy of Arm64RelaxedChoiceTable: what arm64's production code computes, for the reference to follow.
/// @return The policy.
[[nodiscard]] constexpr numerics::RelaxedChoicePolicy arm64RelaxedPolicy() noexcept
{
    auto policy = numerics::RelaxedChoicePolicy::wasmtimeDeterministic();
    for (auto const& row: Arm64RelaxedChoiceTable)
        policy = policy.with(row.opcode, row.choice);
    return policy;
}

static_assert(
    [] {
        if (Arm64RelaxedChoiceTable.size() != numerics::RelaxedOpcodeCount)
            return false;
        for (auto const index: std::views::iota(std::size_t { 0 }, Arm64RelaxedChoiceTable.size()))
            if (numerics::relaxedIndexOf(Arm64RelaxedChoiceTable[index].opcode) != index)
                return false;
        return numerics::checkNormative(arm64RelaxedPolicy()).has_value();
    }(),
    "Arm64RelaxedChoiceTable must hold one row per relaxed operator, in opcode order, its policy normative");

} // namespace isoline::compiler::arm64
