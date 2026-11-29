// SPDX-License-Identifier: Apache-2.0
#pragma once

// The values each trapping float-to-integer truncation converts, as data: the one source of the bounds
// translation checks before it and every backend's own lowering checks or saturates at.

#include <array>
#include <cstdint>
#include <optional>

#include <isoline/compiler/intermediate/Operation.hpp>

namespace isoline::compiler::intermediate
{

/// The open interval of the values a trapping truncation converts: the operand traps IntegerOverflow
/// unless lower < operand < upper, as floats of the operand's type. Each bound is the nearest float of
/// that type outside the integral range, so that the interval holds exactly the values whose integral
/// part the result type holds (numerics::truncTrapping).
struct TruncationBoundRow
{
    Operation operation; ///< The truncation.
    uint64_t lower;      ///< The exclusive lower bound's bits, an f32's zero-extended.
    uint64_t upper;      ///< The exclusive upper bound's bits.
};

/// Every trapping truncation's bounds.
inline constexpr auto TruncationBoundTable = std::to_array<TruncationBoundRow>({
    // -2^31 - 256 (the f32 below -2^31), 2^31.
    { .operation = Operation::I32TruncF32S, .lower = 0xCF00'0001, .upper = 0x4F00'0000 },
    // -1, 2^32.
    { .operation = Operation::I32TruncF32U, .lower = 0xBF80'0000, .upper = 0x4F80'0000 },
    // -2^31 - 1, 2^31.
    { .operation = Operation::I32TruncF64S, .lower = 0xC1E0'0000'0020'0000, .upper = 0x41E0'0000'0000'0000 },
    // -1, 2^32.
    { .operation = Operation::I32TruncF64U, .lower = 0xBFF0'0000'0000'0000, .upper = 0x41F0'0000'0000'0000 },
    // The f32 below -2^63, 2^63.
    { .operation = Operation::I64TruncF32S, .lower = 0xDF00'0001, .upper = 0x5F00'0000 },
    // -1, 2^64.
    { .operation = Operation::I64TruncF32U, .lower = 0xBF80'0000, .upper = 0x5F80'0000 },
    // The f64 below -2^63, 2^63.
    { .operation = Operation::I64TruncF64S, .lower = 0xC3E0'0000'0000'0001, .upper = 0x43E0'0000'0000'0000 },
    // -1, 2^64.
    { .operation = Operation::I64TruncF64U, .lower = 0xBFF0'0000'0000'0000, .upper = 0x43F0'0000'0000'0000 },
});

/// The bounds of truncation @p operation.
/// @return Its row; none for an operation that is no trapping truncation.
[[nodiscard]] constexpr std::optional<TruncationBoundRow> truncationBoundsOf(Operation operation) noexcept
{
    for (auto const& row: TruncationBoundTable)
        if (row.operation == operation)
            return row;
    return std::nullopt;
}

} // namespace isoline::compiler::intermediate
