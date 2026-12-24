// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <compare>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>

#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/ExpressionOperators.hpp>
#include <isoline/symbols/detail/ExpressionTree.hpp>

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

/// The float nearest to a number, as Rust reads a literal beside a float. The text of the number was rounded
/// to that double before, so right beside the middle of two floats it may be the other one.
/// @param value The number.
/// @return It; an infinity if it is beyond the largest.
[[nodiscard]] float nearestFloat(double value) noexcept;

/// The number that a literal is in C. One of Rust's narrow types keeps it, which C's operators promote.
/// @param node The literal.
/// @param addressBits ISymbolSource::addressBits(), the width of C's `long`.
/// @return The number.
[[nodiscard]] Number numberOf(IntegerNode const& node, uint32_t addressBits);

/// The number that a literal with a fraction is in C.
/// @param node The literal.
/// @return A float or a double.
[[nodiscard]] Number numberOf(RealNode const& node);

/// Whether a number counts as true: all but 0 do.
/// @param number The number.
/// @return true if it does.
[[nodiscard]] bool isTrue(Number const& number);

/// How two integers are ordered by their values, whatever their types.
/// @param left The left one.
/// @param right The right one.
/// @return Their order; nothing if one is a real number or an Address.
[[nodiscard]] std::optional<std::strong_ordering> orderByValue(Number const& left, Number const& right);

/// Computes a prefix operator.
/// @param op Not, Negate or Complement.
/// @param operand Its operand.
/// @return The result, a bool for Not.
[[nodiscard]] std::expected<Number, NumberError> compute(Operator op, Number const& operand);

/// Computes an infix operator as C does: in the type that its usual arithmetic conversions give the two,
/// which the compiler's std::common_type tells. An unsigned result wraps. What C has no result for is an
/// error: a signed one that its type does not hold, a division by zero, and a shift by as many bits as the
/// type has. A shift to the left loses bits, `1 << 31` is the least `int`, as in C++ and Rust.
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
