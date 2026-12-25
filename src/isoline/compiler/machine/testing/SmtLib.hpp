// SPDX-License-Identifier: Apache-2.0
#pragma once

// A meaning (machine/Meaning.hpp) as an SMT-LIB 2 term of the theory of fixed-size bit vectors and arrays
// (QF_ABV), for the tools that hand rows to a solver (#531) and for the tests: linked into no shipped binary.
//
// A Variable is the constant `v<index>`, a Constant a `#x` literal of its width (`#b` where the width is not
// a multiple of four), and a Load the concatenation of its bytes, each `(select mem address)` of the array
// `mem` from addresses to bytes, the highest byte first. A comparison is an SMT-LIB Bool where an `ite`
// tests it, and a 1-bit vector anywhere else, as the evaluator computes it. A rotate's count is a term, as
// SMT-LIB's own rotates' is not, so it is spelled with shifts by the count modulo the width. An Apply is an
// application of the uninterpreted function `isoline.<symbol>` its kernel names, which smtLibDeclarationsOf()
// declares.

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

/// The declarations a meaning's SMT-LIB term needs beyond the theory's: one `declare-fun isoline.<symbol>`
/// over bit vectors per numeric kernel its Apply nodes name (#528's E4), in NumericKernel order.
/// @param nodes The meaning's nodes, children before parents.
/// @param root The node its term prints.
/// @return The declarations, one per line; empty where it applies no kernel.
[[nodiscard]] std::string smtLibDeclarationsOf(std::span<MeaningNode const> nodes, uint16_t root);

/// The SMT-LIB 2 term of the memory after a meaning's writes (#528's E7): `mem` with each write's bytes
/// stored,
/// `(store mem address byte)` per byte, little-endian, chained in the writes' order; a conditional write is
/// an `ite` between the memory with its bytes and the memory without. Every term reads `mem`, the memory
/// before the first write, as the evaluator's applyEffects() does.
/// @param nodes The meaning's nodes, children before parents.
/// @param effects Its writes, in order.
/// @return The term, on one line; `mem` where it writes nothing.
[[nodiscard]] std::string smtLibMemoryOf(std::span<MeaningNode const> nodes,
                                         std::span<MemoryEffect const> effects);

} // namespace isoline::compiler::machine::testing
