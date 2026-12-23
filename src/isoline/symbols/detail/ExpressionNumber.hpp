// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <string>

#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/ExpressionOperators.hpp>

namespace isoline::symbols::detail
{

/// A number an expression computes with. A `bool` and whatever is narrower than an `int` is one to all
/// operators but `!`. An Address is compared and asked for its truth; there is no arithmetic on it.
using Number = AnyNumber;

/// Why there is no result. Where it is only the expression knows.
struct NumberError
{
    ExpressionErrorCode code = ExpressionErrorCode::NeedsInteger; ///< Why.
    std::string detail {};                                        ///< ExpressionError::detail.

    /// Equal when both are.
    [[nodiscard]] bool operator==(NumberError const&) const = default;
};

/// Whether a number counts as true: all but 0 do.
/// @param number The number.
/// @return true if it does.
[[nodiscard]] bool isTrue(Number const& number);

/// Computes a prefix operator.
/// @param op Not, Negate or Complement.
/// @param operand Its operand.
/// @return The result, a bool for Not.
[[nodiscard]] std::expected<Number, NumberError> compute(Operator op, Number const& operand);

/// Computes an infix operator in the type that C's usual arithmetic conversions give the two.
///
/// What C has no result for is an error: a signed result that is too large, a division by zero, a shift by
/// too many bits. So is a comparison, or a division, where a conversion makes a difference to what the
/// numbers are: a negative one that becomes unsigned, or an integer that a real type rounds.
/// @param op Any of OperatorForm::Infix. LogicalOr and LogicalAnd are given both sides here; whoever may
/// leave
///           the right one out does so before.
/// @param left The left operand.
/// @param right The right operand.
/// @return The result, a bool for a comparison and for LogicalOr and LogicalAnd.
[[nodiscard]] std::expected<Number, NumberError> compute(Operator op,
                                                         Number const& left,
                                                         Number const& right);

} // namespace isoline::symbols::detail
