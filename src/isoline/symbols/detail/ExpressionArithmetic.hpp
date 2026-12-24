// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <compare>
#include <concepts>
#include <cstdint>
#include <limits>
#include <optional>

#include <isoline/symbols/detail/ExpressionOperators.hpp>

namespace isoline::symbols::detail
{

/// What a comparison says of how its operands are ordered. Those of a NaN are not.
struct ComparisonRow
{
    Operator op;                                   ///< The comparison.
    bool (*holds)(std::partial_ordering) noexcept; ///< Whether it holds.
};

/// Every comparison.
inline constexpr auto Comparisons = std::to_array<ComparisonRow>({
    { .op = Operator::Equal,
      .holds = [](std::partial_ordering order) noexcept { return std::is_eq(order); } },
    { .op = Operator::NotEqual,
      .holds = [](std::partial_ordering order) noexcept { return std::is_neq(order); } },
    { .op = Operator::Less, .holds = [](std::partial_ordering order) noexcept { return std::is_lt(order); } },
    { .op = Operator::LessEqual,
      .holds = [](std::partial_ordering order) noexcept { return std::is_lteq(order); } },
    { .op = Operator::Greater,
      .holds = [](std::partial_ordering order) noexcept { return std::is_gt(order); } },
    { .op = Operator::GreaterEqual,
      .holds = [](std::partial_ordering order) noexcept { return std::is_gteq(order); } },
});

/// The row of a comparison.
/// @param op An operator.
/// @return Its row; nothing for one that does not compare.
[[nodiscard]] constexpr std::optional<ComparisonRow> comparisonOf(Operator op) noexcept
{
    auto const row = std::ranges::find(Comparisons, op, &ComparisonRow::op);
    return row == Comparisons.end() ? std::nullopt : std::optional { *row };
}

/// A sum, a difference or a product as it wraps in its type.
/// @param op Add, Subtract or Multiply.
/// @param left The left operand.
/// @param right The right operand.
/// @return The low bits of the result.
template <std::integral Integer>
[[nodiscard]] constexpr Integer wrapped(Operator op, Integer left, Integer right) noexcept
{
    // In 64 bits without a sign nothing is undefined, and the low bits are those of any narrower type.
    auto const leftBits = static_cast<uint64_t>(+left);
    auto const rightBits = static_cast<uint64_t>(+right);
    if (op == Operator::Add)
        return static_cast<Integer>(leftBits + rightBits);
    return static_cast<Integer>(op == Operator::Subtract ? leftBits - rightBits : leftBits * rightBits);
}

/// Whether a sum, a difference or a product is beyond its type.
/// @param op Add, Subtract or Multiply.
/// @param left The left operand.
/// @param right The right operand.
/// @return true if wrapped() is not the result.
template <std::integral Integer>
[[nodiscard]] constexpr bool isBeyond(Operator op, Integer left, Integer right) noexcept
{
    auto const result = wrapped(op, left, right);
    if (op == Operator::Add)
        return right < Integer {} ? result > left : result < left;
    if (op == Operator::Subtract)
        return right < Integer {} ? result < left : result > left;
    // A product: divided by one of its factors it is the other one.
    if (left == 0 || right == 0)
        return false;
    if constexpr (std::signed_integral<Integer>)
        if (right == -1)
            return left == std::numeric_limits<Integer>::min();
    return result / right != left;
}

/// Whether a quotient or a remainder is beyond its type: that of the least integer and -1.
/// @param left The left operand.
/// @param right The right operand.
/// @return true if it is.
template <std::integral Integer>
[[nodiscard]] constexpr bool isQuotientBeyond(Integer left, Integer right) noexcept
{
    if constexpr (std::signed_integral<Integer>)
        return right == -1 && left == std::numeric_limits<Integer>::min();
    else
        return false;
}

} // namespace isoline::symbols::detail
