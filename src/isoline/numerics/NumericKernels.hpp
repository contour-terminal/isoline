// SPDX-License-Identifier: Apache-2.0
#pragma once

// The numeric kernels a lowering's meaning applies without interpreting them (#528's E4): one enumerator per
// row of NumericKernels.def, its symbol and widths as data a meaning's builder checks its operands against
// and the SMT-LIB printer declares, and applyNumericKernel(), which evaluates one by the kernel every
// executor computes it with (Float.hpp, SimdKernels.hpp).

#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/runtime/Value.hpp>

namespace isoline::numerics
{

/// A float or SIMD-float kernel, by its row of NumericKernels.def.
enum class NumericKernel : uint8_t
{
#define ISOLINE_NUMERIC_KERNEL(Name, Symbol, Operands, OperandBits, ResultBits, Evaluate) Name,
#include <isoline/numerics/NumericKernels.def>
#undef ISOLINE_NUMERIC_KERNEL
};

/// One row of NumericKernels.def.
struct NumericKernelRow
{
    NumericKernel kernel;    ///< The kernel; equal to the row's index.
    std::string_view symbol; ///< Its WebAssembly name, the SMT-LIB function's after `isoline.`.
    uint8_t operands;        ///< How many operands it takes: 1 to 3.
    uint8_t operandBits;     ///< Each operand's width in bits.
    uint8_t resultBits;      ///< Its result's width in bits.
};

/// Every numeric kernel, at the index of its enumerator.
inline constexpr auto NumericKernelTable = std::to_array<NumericKernelRow>({
#define ISOLINE_NUMERIC_KERNEL(Name, Symbol, Operands, OperandBits, ResultBits, Evaluate) \
    { .kernel = NumericKernel::Name,                                                      \
      .symbol = (Symbol),                                                                 \
      .operands = (Operands),                                                             \
      .operandBits = (OperandBits),                                                       \
      .resultBits = (ResultBits) },
#include <isoline/numerics/NumericKernels.def>
#undef ISOLINE_NUMERIC_KERNEL
});

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, NumericKernelTable.size()))
        {
            auto const& row = NumericKernelTable[index];
            if (std::to_underlying(row.kernel) != index || row.operands < 1 || row.operands > 3
                || row.operandBits < 1 || row.operandBits > 128 || row.resultBits < 1 || row.resultBits > 128)
                return false;
        }
        return true;
    }(),
    "NumericKernelTable must hold one row per NumericKernel, at its index, of 1 to 3 operands of at most 128 "
    "bits");

/// The last NumericKernel: NumericKernelTable holds a row per enumerator up to it.
inline constexpr auto LastNumericKernel = static_cast<NumericKernel>(NumericKernelTable.size() - 1);

/// The row of @p kernel.
/// @param kernel The kernel.
/// @return Its row of NumericKernelTable.
[[nodiscard]] constexpr NumericKernelRow const& numericKernelRow(NumericKernel kernel) noexcept
{
    return NumericKernelTable[std::to_underlying(kernel)];
}

/// Evaluates @p kernel on @p operands, each a value of its operand width in the low bits of a V128 (a scalar
/// float's or integer's bits in lane 0, the rest zero), by the kernel every executor computes it with.
/// @param kernel The kernel.
/// @param operands Its operands, numericKernelRow(kernel).operands of them.
/// @return Its result, in the low numericKernelRow(kernel).resultBits bits, the rest zero; a scalar
/// comparison
///         1 or 0.
[[nodiscard]] runtime::V128 applyNumericKernel(NumericKernel kernel,
                                               std::span<runtime::V128 const> operands) noexcept;

} // namespace isoline::numerics
