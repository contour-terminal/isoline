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

/// Reads an expression that a closing brace ends.
/// @param text The text from behind the opening brace on, of any bytes and any length.
/// @return The tree, whose text ends before the brace, or the first thing wrong.
[[nodiscard]] std::expected<ExpressionTree, ExpressionError> parseBracedExpression(std::string_view text);

} // namespace isoline::symbols::detail
