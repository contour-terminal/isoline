// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/machine/testing/KernelEvaluation.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>

#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/numerics/NumericKernels.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::compiler::machine::testing
{

namespace
{
    /// What @p kernel computes on @p operands, by numerics::applyNumericKernel().
    BitVector applied(numerics::NumericKernel kernel, std::span<BitVector const> operands)
    {
        auto vectors = std::array<runtime::V128, 3> {};
        for (auto const position: std::views::iota(std::size_t { 0 }, operands.size()))
            vectors[position] =
                runtime::V128 { .lanes = { operands[position].low, operands[position].high } };
        auto const result = numerics::applyNumericKernel(
            kernel, std::span<runtime::V128 const>(vectors).first(operands.size()));
        return BitVector { .low = result.lanes[0],
                           .high = result.lanes[1],
                           .width = numerics::numericKernelRow(kernel).resultBits };
    }
} // namespace

BitVector evaluateWithKernels(std::span<MeaningNode const> nodes,
                              uint16_t root,
                              std::span<BitVector const> variables)
{
    return evaluateApplying(nodes, root, variables, {}, &applied);
}

BitVector evaluateWithKernels(std::span<MeaningNode const> nodes,
                              uint16_t root,
                              std::span<BitVector const> variables,
                              std::span<uint8_t const> memory)
{
    return evaluateApplying(nodes, root, variables, memory, &applied);
}

} // namespace isoline::compiler::machine::testing
