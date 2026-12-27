// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>

#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/ExpressionTree.hpp>

namespace isoline::symbols::detail
{

/// What an expression's numbers behave by.
struct NumberRules
{
    SourceLanguage language = SourceLanguage::Unknown; ///< ISymbolSource::languageOf() the frame.
    uint32_t addressBits = 32; ///< ISymbolSource::addressBits(), the width of C's `long` and Rust's `usize`.
};

/// Evaluates an expression.
/// @param tree The expression.
/// @param lookup What a name means, as ISymbolSource::lookup() of the frame has it.
/// @param rules What its numbers behave by.
/// @param walk What its walks for names may take, and when to give up.
/// @return The result, or the first thing that has none.
[[nodiscard]] std::expected<ExpressionResult, ExpressionError> evaluateExpression(
    ExpressionTree const& tree,
    NameLookup const& lookup,
    NumberRules const& rules,
    NameWalk walk = NameWalk { MostSearchedInExpression });

} // namespace isoline::symbols::detail
