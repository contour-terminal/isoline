// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/symbols/detail/ExpressionOperators.hpp>

namespace isoline::symbols::detail
{

/// A part of an expression's text.
struct TextRange
{
    uint32_t begin = 0; ///< Its first byte.
    uint32_t end = 0;   ///< The byte behind its last one.

    /// Equal when both are.
    [[nodiscard]] bool operator==(TextRange const&) const = default;
};

/// The part of @p text at @p range.
/// @param text The text.
/// @param range A range of it.
/// @return A view into it.
[[nodiscard]] constexpr std::string_view partOf(std::string_view text, TextRange range) noexcept
{
    return text.substr(range.begin, range.end - range.begin);
}

/// Where a node is in ExpressionTree::nodes.
using NodeIndex = uint32_t;

/// A name to be looked up, `count` or `ns::count`.
struct NameNode
{
    std::string name; ///< The name.
};

/// How the bits of an IntegerNode are read.
enum class IntegerSign : uint8_t
{
    Signed,   ///< As an int64_t.
    Unsigned, ///< As a uint64_t.
};

/// `true` or `false`.
struct BoolNode
{
    bool isTrue = false; ///< Which of them.
};

/// An integer, a character, or one of the words for a null pointer.
struct IntegerNode
{
    uint64_t bits = 0;                      ///< The value.
    IntegerSign sign = IntegerSign::Signed; ///< How to read it.
};

/// How precise a number with a fraction is.
enum class RealPrecision : uint8_t
{
    Double,
    Single, ///< It is a float: `0.1f` is not `0.1`.
};

/// A number with a fraction or an exponent. It is finite.
struct RealNode
{
    double value = 0;                                ///< The value.
    RealPrecision precision = RealPrecision::Double; ///< What it was written for.
};

/// A string, an operand of `==` or `!=`, or what is between `[` and `]`.
struct StringNode
{
    std::string value; ///< Its characters in UTF-8, without quotes and escapes.
};

/// A prefix operator and its operand.
///
/// An Operator::Not is refused where it would be a number for certain (OperatorOperands::Numbers). As an
/// operand of a comparison it is in the tree, and the evaluator must refuse it unless its own operand is a
/// bool: of an integer it is `x == 0` in C and `~x` in Rust.
struct UnaryNode
{
    Operator op;       ///< One of OperatorForm::Prefix.
    NodeIndex operand; ///< What it works on.
};

/// An infix operator, or Operator::Index, and its operands.
struct BinaryNode
{
    Operator op;     ///< The operator.
    NodeIndex left;  ///< The left operand; what is indexed.
    NodeIndex right; ///< The right operand; the index.
};

/// A member of a value.
struct MemberNode
{
    Operator op;      ///< Member or PointerMember, which mean the same.
    NodeIndex object; ///< Whose member it is.
    /// The member's name, never empty. Digits alone are the number of a tuple's member, `0` of Rust's `t.0`,
    /// which debug information calls `__0`.
    std::string name;
};

/// Whether a part of an expression has parentheses of its own.
enum class Grouping : uint8_t
{
    None,
    Parentheses,
};

/// One value of an expression, and how it comes about.
struct ExpressionNode
{
    std::variant<NameNode, BoolNode, IntegerNode, RealNode, StringNode, UnaryNode, BinaryNode, MemberNode>
        content;
    TextRange range {};                 ///< Its text, with its parentheses, for an error about it.
    Grouping grouping = Grouping::None; ///< Whether the range begins and ends with parentheses.
    uint32_t depth = 1;                 ///< The nodes on the longest way down from it, itself included.
};

/// An expression, taken apart.
///
/// A node's operands stand before it, so the last one is the whole expression. Its depth is at most
/// MaxExpressionDepth: whoever walks the tree may recurse.
struct ExpressionTree
{
    std::string text;                  ///< What was read.
    std::vector<ExpressionNode> nodes; ///< The nodes, never none.
};

} // namespace isoline::symbols::detail
