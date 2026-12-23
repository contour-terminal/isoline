// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <string_view>

#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/detail/ExpressionTree.hpp>

namespace isoline::symbols::detail
{

/// Reads an expression.
/// @param text The text, of any bytes.
/// @return The tree, or the first thing wrong with the text.
[[nodiscard]] std::expected<ExpressionTree, ExpressionError> parseExpression(std::string_view text);

} // namespace isoline::symbols::detail
