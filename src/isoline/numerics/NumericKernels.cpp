// SPDX-License-Identifier: Apache-2.0
#include <isoline/numerics/NumericKernels.hpp>

#include <cstdint>
#include <span>
#include <utility>

#include <isoline/binary/Opcode.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/numerics/Float.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::numerics
{

namespace
{
    using binary::Opcode;
    using runtime::F32;
    using runtime::F64;
    using runtime::I32;
    using runtime::I64;
    using runtime::V128;

    /// The scalar of type @p Box in @p vector's low bits.
    template <typename Box>
    [[nodiscard]] Box scalarOf(V128 vector) noexcept
    {
        return Box { static_cast<decltype(Box::bits)>(vector.lanes[0]) };
    }

    /// @p value's bits in a V128's low bits.
    template <typename Box>
    [[nodiscard]] V128 vectorOf(Box value) noexcept
    {
        return V128 { .lanes = { uint64_t { value.bits }, 0 } };
    }

    template <typename Box, Box (*Kernel)(Box) noexcept>
    [[nodiscard]] V128 unary(std::span<V128 const> operands) noexcept
    {
        return vectorOf(Kernel(scalarOf<Box>(operands[0])));
    }

    template <typename Box, Box (*Kernel)(Box, Box) noexcept>
    [[nodiscard]] V128 binary(std::span<V128 const> operands) noexcept
    {
        return vectorOf(Kernel(scalarOf<Box>(operands[0]), scalarOf<Box>(operands[1])));
    }

    template <typename Box, bool (*Kernel)(Box, Box) noexcept>
    [[nodiscard]] V128 comparison(std::span<V128 const> operands) noexcept
    {
        return V128 { .lanes = { Kernel(scalarOf<Box>(operands[0]), scalarOf<Box>(operands[1])) ? 1U : 0U,
                                 0 } };
    }

    template <typename To, typename From, To (*Kernel)(From) noexcept>
    [[nodiscard]] V128 conversion(std::span<V128 const> operands) noexcept
    {
        return vectorOf(Kernel(scalarOf<From>(operands[0])));
    }

    template <Opcode Operator>
    [[nodiscard]] V128 simdUnary(std::span<V128 const> operands) noexcept
    {
        return simdUnaryKernel(Operator)(operands[0]);
    }

    template <Opcode Operator>
    [[nodiscard]] V128 simdBinary(std::span<V128 const> operands) noexcept
    {
        return simdBinaryKernel(Operator)(operands[0], operands[1]);
    }

    template <Opcode Operator, uint8_t Choice>
    [[nodiscard]] V128 relaxed(std::span<V128 const> operands) noexcept
    {
        return evaluateRelaxed(Operator, Choice, operands);
    }

    /// What evaluates a kernel of its operands.
    using Evaluator = V128 (*)(std::span<V128 const>) noexcept;

    /// Every kernel's evaluator, at its NumericKernel's index.
    constexpr auto Evaluators = std::to_array<Evaluator>({
#define ISOLINE_NUMERIC_KERNEL(Name, Symbol, Operands, OperandBits, ResultBits, Evaluate) Evaluate,
#include <isoline/numerics/NumericKernels.def>
#undef ISOLINE_NUMERIC_KERNEL
    });

} // namespace

V128 applyNumericKernel(NumericKernel kernel, std::span<V128 const> operands) noexcept
{
    ISOLINE_PRECONDITION(operands.size() == numericKernelRow(kernel).operands);
    return Evaluators[std::to_underlying(kernel)](operands);
}

} // namespace isoline::numerics
