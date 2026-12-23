// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <variant>

#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/detail/ExpressionOperators.hpp>

namespace isoline::symbols::detail
{

/// Where a pointer leads to. It is compared and asked for its truth; there is no arithmetic on it.
struct Address
{
    uint64_t value = 0; ///< The address.
};

/// A number an expression computes with.
///
/// The types are C's after its promotions, but for the width: every integer has 64 bits. So a `bool` is an
/// integer to all but `!`, a signed and an unsigned one give an unsigned one, and a float is one as long as
/// no double is beside it.
using Number = std::variant<bool, int64_t, uint64_t, float, double, Address>;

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

/// Computes an infix operator. Integers wrap at 64 bits, and are compared by what they are: -1 is less than
/// every unsigned number, and 2^53 + 1 is not equal to the double 2^53.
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
