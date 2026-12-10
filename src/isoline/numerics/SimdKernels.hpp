// SPDX-License-Identifier: Apache-2.0
#pragma once

// The SIMD operator kernels every executor evaluates vector instructions with, one per opcode, built
// on the typed scalar kernels of Integer.hpp and Float.hpp through SimdLanes.hpp's templates: each
// is a plain function of v128 operands, with no boxed runtime::Value, no std::expected and no check
// per lane. An executor resolves an opcode to its kernel once (the interpreter at lowering, the
// reference interpreter per instruction) and calls it.
//
// Relaxed SIMD: the wg-3.0 text's deterministic profile, every relaxed parameter at 0
// (RelaxedChoicePolicy::deterministic(), RelaxedResults.hpp).
//
// Each relaxed operator may give any result of a set the spec allows; Isoline's kernels give one, the same on
// every host and in both execution modes: the text's deterministic profile, which the interpreter therefore
// computes, and the reference interpreter by default. Each relaxed kernel evaluates the choice of
// RelaxedResults.hpp that the profile names, so the choice is that file's data. A NaN result is the
// canonical NaN, as everywhere in Isoline.
//
//   relaxed_swizzle             i8x16.swizzle: an index of 16 or more gives 0
//   relaxed_trunc_*             trunc_sat_* (NaN 0, saturating)
//   f32x4/f64x2.relaxed_madd    a * b rounded, then + c rounded: unfused
//   f32x4/f64x2.relaxed_nmadd   -a * b + c, unfused
//   *.relaxed_laneselect        v128.bitselect: bit by bit, not by each lane's top
//   relaxed_min, relaxed_max    f32x4/f64x2.min and .max (-0 < +0, a NaN wins)
//   relaxed_q15mulr_s           i16x8.q15mulr_sat_s: 0x8000 * 0x8000 is 0x7FFF
//   relaxed_dot_i8x16_i7x16_s   both operands signed, the pair sum saturated to
//                               i16: two products of -128 * -128 give 0x7FFF
//   relaxed_dot_..._add_s       both signed, each pair sum saturated to i16, the
//                               two summed in 32 bits, + c wrapping
//
// Wasmtime's deterministic profile (Config::relaxed_simd_deterministic) and the spec's reference interpreter
// fuse madd and nmadd, and wrap the dot product's pair sum or sum the four products exactly: choice 0 of
// RelaxedResults.hpp, which is not the text's profile.

#include <array>
#include <cstddef>
#include <cstdint>

#include <isoline/binary/Opcode.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::numerics
{

/// A unary vector operator: v128.not, or a lane-wise one (neg, abs, sqrt, rounding, an extension
/// or a conversion).
using SimdUnaryKernel = runtime::V128 (*)(runtime::V128) noexcept;

/// A binary vector operator: a bitwise one, swizzle, or a lane-wise arithmetic operator or
/// comparison, integer or float, relaxed SIMD's binary operators included; lhs is the lower operand
/// on the stack.
using SimdBinaryKernel = runtime::V128 (*)(runtime::V128, runtime::V128) noexcept;

/// A ternary vector operator: v128.bitselect, or relaxed SIMD's madd, nmadd, laneselect or dot_add;
/// the operands in stack order, the lowest first.
using SimdTernaryKernel = runtime::V128 (*)(runtime::V128, runtime::V128, runtime::V128) noexcept;

/// A vector test: any_true, all_true or bitmask, an i32 result.
using SimdTestKernel = runtime::I32 (*)(runtime::V128) noexcept;

/// A lane-wise shift by the i32 count on top of the stack, taken modulo the lane width.
using SimdShiftKernel = runtime::V128 (*)(runtime::V128, uint32_t) noexcept;

namespace detail
{
    /// Each opcode's kernel of a shape, by opcode, nullptr where it has another shape: what the
    /// getters below read, so that a lookup is one load at the call site. SimdKernels.cpp builds
    /// them at compile time from its one table of SIMD operators.
    extern std::array<SimdUnaryKernel, binary::OpcodeCount> const unaryKernels;
    extern std::array<SimdBinaryKernel, binary::OpcodeCount> const binaryKernels;   ///< As unaryKernels.
    extern std::array<SimdTernaryKernel, binary::OpcodeCount> const ternaryKernels; ///< As unaryKernels.
    extern std::array<SimdTestKernel, binary::OpcodeCount> const testKernels;       ///< As unaryKernels.
    extern std::array<SimdShiftKernel, binary::OpcodeCount> const shiftKernels;     ///< As unaryKernels.
} // namespace detail

/// The kernel of a unary vector operator.
/// @param opcode Any instruction.
/// @return Its kernel, or nullptr when simdShape(opcode) is not Unary.
[[nodiscard]] inline SimdUnaryKernel simdUnaryKernel(binary::Opcode opcode) noexcept
{
    return detail::unaryKernels[static_cast<std::size_t>(opcode)];
}

/// The kernel of a binary vector operator.
/// @param opcode Any instruction.
/// @return Its kernel, or nullptr when simdShape(opcode) is not Binary.
[[nodiscard]] inline SimdBinaryKernel simdBinaryKernel(binary::Opcode opcode) noexcept
{
    return detail::binaryKernels[static_cast<std::size_t>(opcode)];
}

/// The kernel of a ternary vector operator.
/// @param opcode Any instruction.
/// @return Its kernel, or nullptr when simdShape(opcode) is not Ternary.
[[nodiscard]] inline SimdTernaryKernel simdTernaryKernel(binary::Opcode opcode) noexcept
{
    return detail::ternaryKernels[static_cast<std::size_t>(opcode)];
}

/// The kernel of a vector test.
/// @param opcode Any instruction.
/// @return Its kernel, or nullptr when simdShape(opcode) is not Test.
[[nodiscard]] inline SimdTestKernel simdTestKernel(binary::Opcode opcode) noexcept
{
    return detail::testKernels[static_cast<std::size_t>(opcode)];
}

/// The kernel of a lane-wise shift.
/// @param opcode Any instruction.
/// @return Its kernel, or nullptr when simdShape(opcode) is not Shift.
[[nodiscard]] inline SimdShiftKernel simdShiftKernel(binary::Opcode opcode) noexcept
{
    return detail::shiftKernels[static_cast<std::size_t>(opcode)];
}

} // namespace isoline::numerics
