// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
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
/// @param addressBits ISymbolSource::addressBits(), the width of C's `long`.
/// @return The result, or the first thing that has none.
[[nodiscard]] std::expected<ExpressionResult, ExpressionError> evaluateExpression(
    ExpressionTree const& tree,
    std::function<Lookup(std::string_view name)> const& lookup,
    uint32_t addressBits);

} // namespace isoline::symbols::detail
