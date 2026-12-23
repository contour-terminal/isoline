// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <functional>
#include <string_view>

#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/ExpressionTree.hpp>

namespace isoline::symbols::detail
{

/// Evaluates an expression.
/// @param tree The expression.
/// @param lookup What a name means, as ISymbolSource::lookup() of the frame has it.
/// @return The result, or the first thing that has none.
[[nodiscard]] std::expected<ExpressionResult, ExpressionError> evaluateExpression(
    ExpressionTree const& tree, std::function<Lookup(std::string_view name)> const& lookup);

} // namespace isoline::symbols::detail
