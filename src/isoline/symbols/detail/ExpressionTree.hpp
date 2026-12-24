// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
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

/// A name to be looked up: `count`, `ns::count`, or `::count` for one of the global scope.
struct NameNode
{
    std::string name; ///< The name.
};

/// The type of an integer, which is C's: an `int`, an `unsigned int`, or one of the two of 64 bits.
enum class IntegerType : uint8_t
{
    Signed32,
    Unsigned32,
    Signed64,
    Unsigned64,
};

/// `true` or `false`.
struct BoolNode
{
    bool isTrue = false; ///< Which of them.
};

/// The suffix of an integer, as far as IntegerNode::type does not tell it.
enum class IntegerSuffix : uint8_t
{
    None, ///< In Rust the integer has the type of what it is computed with.
    Signed8,
    Unsigned8,
    Signed16,
    Unsigned16,
    Wide, ///< One of C's, or one of Rust's of 32 bits and more.
};

/// How an integer is written.
enum class IntegerForm : uint8_t
{
    Digits,
    Character, ///< In single quotes, as the keys of a map of characters are.
};

/// An integer, a character, or one of the words for a null pointer.
struct IntegerNode
{
    uint64_t bits = 0; ///< The value; a negative one as an int64_t has it.
    /// Its type, which holds the value, for a guest whose addresses have 32 bits, and for one of 64. The two
    /// differ for C's `long` and Rust's `usize`.
    IntegerType type = IntegerType::Signed32;
    IntegerType wideType = IntegerType::Signed32;
    IntegerSuffix suffix = IntegerSuffix::None; ///< What stands behind it.
    IntegerForm form = IntegerForm::Digits;     ///< How it is written.
};

/// How precise a number with a fraction is.
enum class RealPrecision : uint8_t
{
    Unstated, ///< It has no suffix: a double in C, and in Rust what it is computed with.
    Double,
    Single, ///< It is a float: `0.1f` is not `0.1`.
};

/// A number with a fraction or an exponent. It is finite.
struct RealNode
{
    double value = 0;                                  ///< The value.
    RealPrecision precision = RealPrecision::Unstated; ///< What it was written for.
};

/// A string, an operand of `==` or `!=`, or what is between `[` and `]`.
struct StringNode
{
    std::string value; ///< Its characters in UTF-8, without quotes and escapes.
};

/// A prefix operator and its operand.
///
/// An Operator::Not of an integer is `x == 0` in C and `~x` in Rust. So the evaluator, which knows the
/// language, refuses it in any but Rust where it is a number (OperatorOperands::Numbers), and as an operand
/// of a comparison unless what is behind the last of its `!` is a bool.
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

/// The operand of a node that is an Operator::Not.
/// @param node The node.
/// @return Its operand; nothing for any other node.
[[nodiscard]] std::optional<NodeIndex> negatedBy(ExpressionNode const& node);

/// What to write for a `!x` that is refused, MisplacedNot's detail.
/// @param text The expression's text.
/// @param nodes Its nodes, or those read so far.
/// @param negation The `!x`.
/// @return Both ways to write what may be meant.
[[nodiscard]] std::string insteadOfNot(std::string_view text,
                                       std::span<ExpressionNode const> nodes,
                                       NodeIndex negation);

} // namespace isoline::symbols::detail
