// SPDX-License-Identifier: Apache-2.0
#pragma once

// Whether an arm64 division checks its one overflowing quotient, a Divide row's parameter (Selection.def),
// and which result a division by a constant computes, a DivideByConstant row's: on their own so that the
// selection table names them without the lowering sequences that interpret them.

#include <cstdint>

namespace isoline::compiler::arm64
{

/// Whether a division traps the one quotient that overflows, the minimum divided by −1.
enum class DivisionOverflow : uint8_t
{
    Unchecked, ///< None can: an unsigned division, or a remainder (msub gives 0 for it).
    Trapped,   ///< div_s: IntegerOverflow, which sdiv itself would not raise (it gives the minimum).
};

/// Which of a division's results a division by a constant computes.
enum class DivisionResult : uint8_t
{
    Quotient,  ///< div_u.
    Remainder, ///< rem_u: the dividend less the quotient times the divisor.
};

} // namespace isoline::compiler::arm64
