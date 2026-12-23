// SPDX-License-Identifier: Apache-2.0
#pragma once

// An expression's tree as text, for its tests and its fuzz target.

#include <bit>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>

#include <isoline/symbols/detail/ExpressionOperators.hpp>
#include <isoline/symbols/detail/ExpressionTree.hpp>

namespace isoline::symbols::testing
{

/// A string as an expression writes it.
[[nodiscard]] inline std::string stringLiteral(std::string_view value)
{
    auto text = std::string { "\"" };
    for (auto const character: value)
    {
        if (character == '"' || character == '\\')
            text.push_back('\\');
        text.push_back(character);
    }
    text.push_back('"');
    return text;
}

/// A number with a fraction, as an expression writes it.
[[nodiscard]] inline std::string realLiteral(double value)
{
    auto text = std::format("{}", value);
    if (text.find_first_of(".e") == std::string::npos)
        text.append(".0");
    return text;
}

/// An integer, as an expression writes it.
[[nodiscard]] inline std::string integerLiteral(detail::IntegerNode const& integer)
{
    using enum detail::IntegerType;
    constexpr auto LargestInt = uint64_t { 0x7fff'ffff };
    constexpr auto LargestUnsignedInt = uint64_t { 0xffff'ffff };
    auto const value = std::bit_cast<int64_t>(integer.bits);
    switch (integer.type)
    {
        case Signed32: break;
        case Unsigned32: return std::format("{}u", integer.bits);
        case Signed64:
            if (integer.bits <= LargestInt)
                return std::format("{}ll", value);
            break;
        case Unsigned64:
            return std::format("{}{}", integer.bits, integer.bits <= LargestUnsignedInt ? "ull" : "u");
    }
    return value < 0 ? std::format("({})", value) : std::format("{}", value);
}

/// The expression at a node with parentheses around every operation, so that it does not depend on any order
/// of operators. Reading it again gives the same tree.
/// @param tree The tree.
/// @param index The node.
/// @return The text: `((a + b) == 3)`.
[[nodiscard]] inline std::string grouped(detail::ExpressionTree const& tree, detail::NodeIndex index)
{
    return std::visit(
        [&]<typename Node>(Node const& node) -> std::string {
            if constexpr (std::is_same_v<Node, detail::NameNode>)
                return node.name;
            else if constexpr (std::is_same_v<Node, detail::BoolNode>)
                return node.isTrue ? "true" : "false";
            else if constexpr (std::is_same_v<Node, detail::IntegerNode>)
                return integerLiteral(node);
            else if constexpr (std::is_same_v<Node, detail::RealNode>)
                return realLiteral(node.value);
            else if constexpr (std::is_same_v<Node, detail::StringNode>)
                return stringLiteral(node.value);
            else if constexpr (std::is_same_v<Node, detail::UnaryNode>)
                // The blank keeps `- -1` two signs.
                return std::format("({} {})", detail::rowOf(node.op).text, grouped(tree, node.operand));
            else if constexpr (std::is_same_v<Node, detail::MemberNode>)
            {
                // `9.x` and `0.5.1` would be malformed numbers.
                auto const& content = tree.nodes[node.object].content;
                auto const isNumber = std::holds_alternative<detail::IntegerNode>(content)
                                      || std::holds_alternative<detail::RealNode>(content);
                auto const object = grouped(tree, node.object);
                return std::format("({}{}{})",
                                   isNumber ? std::format("({})", object) : object,
                                   detail::rowOf(node.op).text,
                                   node.name);
            }
            else if (node.op == detail::Operator::Index)
                return std::format("({}[{}])", grouped(tree, node.left), grouped(tree, node.right));
            else
                return std::format("({} {} {})",
                                   grouped(tree, node.left),
                                   detail::rowOf(node.op).text,
                                   grouped(tree, node.right));
        },
        tree.nodes[index].content);
}

/// The whole expression with parentheses around every operation.
/// @param tree The tree.
/// @return The text.
[[nodiscard]] inline std::string grouped(detail::ExpressionTree const& tree)
{
    return grouped(tree, static_cast<detail::NodeIndex>(tree.nodes.size() - 1));
}

} // namespace isoline::symbols::testing
