// SPDX-License-Identifier: Apache-2.0
#pragma once

// Whether an arm64 division checks its one overflowing quotient: a Divide row's parameter (Selection.def),
// on its own so that the selection table names it without the lowering sequences that interpret it.

#include <cstdint>

namespace isoline::compiler::arm64
{

/// Whether a division traps the one quotient that overflows, the minimum divided by −1.
enum class DivisionOverflow : uint8_t
{
    Unchecked, ///< None can: an unsigned division, or a remainder (msub gives 0 for it).
    Trapped,   ///< div_s: IntegerOverflow, which sdiv itself would not raise (it gives the minimum).
};

} // namespace isoline::compiler::arm64
