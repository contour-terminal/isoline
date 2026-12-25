// SPDX-License-Identifier: Apache-2.0
#pragma once

// A meaning (machine/Meaning.hpp) as an SMT-LIB 2 term of the theory of fixed-size bit vectors and arrays
// (QF_ABV), for the tools that hand rows to a solver (#531) and for the tests: linked into no shipped binary.
//
// A Variable is the constant `v<index>`, a Constant a `#x` literal of its width (`#b` where the width is not
// a multiple of four), and a Load the concatenation of its bytes, each `(select mem address)` of the array
// `mem` from addresses to bytes, the highest byte first. A comparison is an SMT-LIB Bool where an `ite`
// tests it, and a 1-bit vector anywhere else, as the evaluator computes it. A rotate's count is a term, as
// SMT-LIB's own rotates' is not, so it is spelled with shifts by the count modulo the width.

#include <cstdint>
#include <span>
#include <string>

#include <isoline/compiler/machine/Meaning.hpp>

namespace isoline::compiler::machine::testing
{

/// The SMT-LIB 2 term of a meaning.
/// @param nodes The meaning's nodes, children before parents.
/// @param root The node to print.
/// @return The term, on one line.
[[nodiscard]] std::string smtLibOf(std::span<MeaningNode const> nodes, uint16_t root);

} // namespace isoline::compiler::machine::testing
