// SPDX-License-Identifier: Apache-2.0
#pragma once

// The check that the build's floating-point contraction row (cmake/IsolinePedantic.cmake) takes effect: the
// same a * b + c, compiled once under the row and once under the contraction it forbids.

namespace isoline::testing
{

/// a * b + c, in a translation unit compiled with Isoline's compile options, optimized: two roundings.
/// @param a The multiplicand.
/// @param b The multiplier.
/// @param c The addend.
/// @return The rounded product plus @p c, rounded.
[[nodiscard]] double multiplyAddUnderThePolicy(double a, double b, double c) noexcept;

/// a * b + c, in a translation unit compiled with contraction allowed, optimized: one rounding wherever the
/// compiler fuses it, which it does where the host has a fused multiply-add (arm64, x86-64 with FMA).
/// @param a The multiplicand.
/// @param b The multiplier.
/// @param c The addend.
/// @return The product plus @p c, rounded once or twice.
[[nodiscard]] double multiplyAddContracted(double a, double b, double c) noexcept;

} // namespace isoline::testing
