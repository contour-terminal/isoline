// SPDX-License-Identifier: Apache-2.0
// isoline_expression_fuzzer: reads each input as an expression of a debugger's client (isoline::symbols).
// What is refused says where, within the text, and in words that can be shown. What is read keeps the bounds
// of its tree, and read again with parentheses around every operation it is the same expression.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

#include "ComponentFuzzTargets.hpp"
#include <isoline/binary/ByteReader.hpp>
#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/detail/ExpressionParser.hpp>
#include <isoline/symbols/detail/ExpressionTree.hpp>
#include <isoline/symbols/testing/ExpressionText.hpp>

namespace
{

namespace symbols = isoline::symbols;
using symbols::ExpressionErrorCode;
using symbols::detail::ExpressionNode;
using symbols::detail::ExpressionTree;
using symbols::detail::NodeIndex;

using Finding = std::expected<void, std::string>;

/// Holds an error to the text it is about.
[[nodiscard]] Finding checkError(symbols::ExpressionError const& error, std::string_view text)
{
    auto const size = text.size();
    if (error.offset > size || error.length > size - error.offset)
        return std::unexpected { std::format(
            "an error at {} of {} bytes in a text of {}", error.offset, error.length, size) };
    auto const words = symbols::describe(error, text);
    auto const isShown = std::ranges::none_of(
        words, [](char character) { return static_cast<uint8_t>(character) < 0x20 || character == 0x7f; });
    if (!isShown || !isoline::binary::isValidUtf8(std::as_bytes(std::span { words })))
        return std::unexpected { std::format("an error at {} cannot be shown", error.offset) };
    return {};
}

/// The operands of a node.
[[nodiscard]] std::vector<NodeIndex> operandsOf(ExpressionNode const& node)
{
    return std::visit(
        []<typename Node>(Node const& content) -> std::vector<NodeIndex> {
            if constexpr (std::is_same_v<Node, symbols::detail::UnaryNode>)
                return { content.operand };
            else if constexpr (std::is_same_v<Node, symbols::detail::BinaryNode>)
                return { content.left, content.right };
            else if constexpr (std::is_same_v<Node, symbols::detail::MemberNode>)
                return { content.object };
            else
                return {};
        },
        node.content);
}

/// Holds a tree to what ExpressionTree promises.
[[nodiscard]] Finding checkTree(ExpressionTree const& tree)
{
    if (tree.nodes.empty() || tree.nodes.size() > tree.text.size())
        return std::unexpected { std::format(
            "{} nodes out of a text of {} bytes", tree.nodes.size(), tree.text.size()) };
    auto index = NodeIndex { 0 };
    for (auto const& node: tree.nodes)
    {
        if (node.range.begin >= node.range.end || node.range.end > tree.text.size())
            return std::unexpected { std::format("node {} is outside of the text", index) };
        auto depth = uint32_t { 1 };
        for (auto const operand: operandsOf(node))
        {
            if (operand >= index)
                return std::unexpected { std::format(
                    "node {} stands before its operand {}", index, operand) };
            auto const& inner = tree.nodes[operand];
            if (inner.range.begin < node.range.begin || inner.range.end > node.range.end)
                return std::unexpected { std::format(
                    "node {} does not hold its operand {}", index, operand) };
            depth = std::max(depth, inner.depth + 1);
        }
        if (node.depth != depth || depth > symbols::MaxExpressionDepth)
            return std::unexpected { std::format("node {} is {} deep, not {}", index, depth, node.depth) };
        ++index;
    }
    return {};
}

/// Reads the expression again with parentheses around every operation.
[[nodiscard]] Finding checkReadAgain(ExpressionTree const& tree)
{
    auto const text = symbols::testing::grouped(tree);
    auto const again = symbols::detail::parseExpression(text);
    if (again.has_value())
    {
        if (symbols::testing::grouped(*again) != text)
            return std::unexpected { std::format("{} is read as another expression", text) };
        return {};
    }
    // The parentheses make it longer, and an operation with brackets of its own is two levels.
    auto const code = again.error().code;
    if (code == ExpressionErrorCode::TooLong || code == ExpressionErrorCode::TooDeep)
        return {};
    return std::unexpected { std::format("{} is refused: {}", text, symbols::describe(again.error(), text)) };
}

/// Reads an expression that a brace ends.
[[nodiscard]] Finding checkBraced(std::string_view text)
{
    auto const tree = symbols::detail::parseBracedExpression(text);
    if (!tree.has_value())
        return checkError(tree.error(), text);
    if (tree->text.size() >= text.size() || text[tree->text.size()] != '}' || !text.starts_with(tree->text))
        return std::unexpected { std::format("an expression of {} bytes ends at no brace",
                                             tree->text.size()) };
    auto const alone = symbols::detail::parseExpression(tree->text);
    if (!alone.has_value() || symbols::testing::grouped(*alone) != symbols::testing::grouped(*tree))
        return std::unexpected { std::format("{} is another expression without its brace", tree->text) };
    return checkTree(*tree);
}

/// expression: reads @p input as an expression (the file's comment).
[[nodiscard]] Finding runExpression(std::span<std::byte const> input)
{
    auto text = std::string {};
    text.reserve(input.size());
    for (auto const byte: input)
        text.push_back(static_cast<char>(byte));
    if (auto const braced = checkBraced(text); !braced)
        return braced;
    auto const tree = symbols::detail::parseExpression(text);
    if (!tree.has_value())
        return checkError(tree.error(), text);
    // What follows the brace does not matter.
    auto const braced = symbols::detail::parseBracedExpression(text + "}\"\xff");
    if (!braced.has_value() || braced->text != text)
        return std::unexpected { std::format("{} does not end at a brace", text) };
    return checkTree(*tree).and_then([&] { return checkReadAgain(*tree); });
}

} // namespace

isoline::fuzz::component::ComponentFuzzTarget const isoline::fuzz::component::thisTarget {
    .name = "isoline_expression_fuzzer",
    .run = &runExpression,
};
