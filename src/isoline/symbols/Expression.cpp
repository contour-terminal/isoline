// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/Expression.hpp>

#include <expected>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/symbols/detail/ExpressionParser.hpp>
#include <isoline/symbols/detail/ExpressionTree.hpp>

namespace isoline::symbols
{

std::string describe(ExpressionError const& error)
{
    auto text = std::format(
        "column {}: {}", error.offset + 1, ExpressionErrorTable[std::to_underlying(error.code)].message);
    if (!error.detail.empty())
        text.append(": ").append(error.detail);
    return text;
}

Expression::Expression(std::shared_ptr<detail::ExpressionTree const> tree) noexcept: _tree { std::move(tree) }
{
}

std::expected<Expression, ExpressionError> Expression::parse(std::string_view text)
{
    return detail::parseExpression(text).transform([](detail::ExpressionTree tree) {
        return Expression { std::make_shared<detail::ExpressionTree const>(std::move(tree)) };
    });
}

std::expected<Expression, ExpressionError> Expression::parseBraced(std::string_view text)
{
    return detail::parseBracedExpression(text).transform([](detail::ExpressionTree tree) {
        return Expression { std::make_shared<detail::ExpressionTree const>(std::move(tree)) };
    });
}

std::string_view Expression::text() const noexcept
{
    return _tree->text;
}

} // namespace isoline::symbols
