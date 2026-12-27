// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/Expression.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/symbols/detail/ExpressionEvaluator.hpp>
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

ExpressionResult::ExpressionResult(std::optional<Value> value,
                                   std::string text,
                                   std::expected<bool, std::string> truth,
                                   std::string doubt):
    _value { std::move(value) },
    _text { std::move(text) },
    _truth { std::move(truth) },
    _doubt { std::move(doubt) }
{
}

std::expected<bool, std::string> ExpressionResult::holds() const
{
    if (!_doubt.empty())
        return std::unexpected { _doubt };
    if (!_truth.has_value() && _truth.error().empty())
        return std::unexpected { std::format("the condition is no number: {}", text()) };
    return _truth;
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

std::expected<ExpressionResult, ExpressionError> Expression::evaluate(ISymbolSource& source,
                                                                      LogicalFrame const& frame,
                                                                      IGuest& guest,
                                                                      NameWalk walk) const
{
    return evaluate(
        [&](std::string_view name, NameWalk& shared) { return source.lookup(frame, name, guest, shared); },
        source.languageOf(frame),
        source.addressBits(),
        std::move(walk));
}

std::expected<ExpressionResult, ExpressionError> Expression::evaluate(NameLookup const& lookup,
                                                                      SourceLanguage language,
                                                                      uint32_t addressBits,
                                                                      NameWalk walk) const
{
    return detail::evaluateExpression(
        *_tree, lookup, { .language = language, .addressBits = addressBits }, std::move(walk));
}

std::string_view Expression::text() const noexcept
{
    return _tree->text;
}

} // namespace isoline::symbols
