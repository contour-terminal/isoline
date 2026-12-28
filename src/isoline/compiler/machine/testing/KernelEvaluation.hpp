// SPDX-License-Identifier: Apache-2.0
#pragma once

// A meaning evaluated with its numeric kernels (#528's E4): evaluate() refuses MeaningOp::Apply, which a
// solver sees as an uninterpreted function; the tests that spot-check a float or SIMD-float meaning on chosen
// values evaluate each Apply by the kernel every executor computes it with (numerics::applyNumericKernel()).
// Linked into the tests only.

#include <cstdint>
#include <span>

#include <isoline/compiler/machine/Meaning.hpp>

namespace isoline::compiler::machine::testing
{

/// What a meaning computes on given values of its variables, its Apply nodes by their numeric kernels.
/// @param nodes The meaning's nodes, children before parents.
/// @param root The node to compute.
/// @param variables The values of its variables, by index.
/// @return The value of @p root, at its width.
[[nodiscard]] BitVector evaluateWithKernels(std::span<MeaningNode const> nodes,
                                            uint16_t root,
                                            std::span<BitVector const> variables);

/// What a meaning computes on given values of its variables and memory, its Apply nodes by their numeric
/// kernels.
/// @param nodes The meaning's nodes, children before parents.
/// @param root The node to compute.
/// @param variables The values of its variables, by index.
/// @param memory The memory its Load nodes read, from address 0.
/// @return The value of @p root, at its width.
[[nodiscard]] BitVector evaluateWithKernels(std::span<MeaningNode const> nodes,
                                            uint16_t root,
                                            std::span<BitVector const> variables,
                                            std::span<uint8_t const> memory);

} // namespace isoline::compiler::machine::testing
