// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/Expression.hpp>

#include <algorithm>
#include <cstdint>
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

std::string describe(ExpressionError const& error, std::string_view text)
{
    // Each character of UTF-8 has one byte that does not go on with another.
    auto const isFirst = [](char byte) {
        return (static_cast<uint8_t>(byte) & 0b1100'0000U) != 0b1000'0000U;
    };
    auto const before = std::ranges::count_if(text.substr(0, error.offset), isFirst);
    auto words = std::format(
        "column {}: {}", before + 1, ExpressionErrorTable[std::to_underlying(error.code)].message);
    if (!error.detail.empty())
        words.append(": ").append(error.detail);
    return words;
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
