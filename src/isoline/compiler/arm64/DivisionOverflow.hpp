// SPDX-License-Identifier: Apache-2.0
#pragma once

// Which result an arm64 division by a constant computes, a DivideByConstant row's parameter (Selection.def): on
// its own so that the selection table names it without the lowering sequence that interprets it. (A division by
// a register is steps, StepRows.def: its rows say whether it checks the one overflowing quotient.)

#include <cstdint>

namespace isoline::compiler::arm64
{

/// Which of a division's results a division by a constant computes.
enum class DivisionResult : uint8_t
{
    Quotient,  ///< div_u.
    Remainder, ///< rem_u: the dividend less the quotient times the divisor.
};

} // namespace isoline::compiler::arm64
