// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>
#include <utility>

#include <isoline/symbols/Expression.hpp>

namespace isoline::symbols::detail
{

/// An operator of an expression. The enumerators are the rows of OperatorTable, in the same order.
enum class Operator : uint8_t
{
    LogicalOr,
    LogicalAnd,
    Equal,
    NotEqual,
    Less,
    LessEqual,
    Greater,
    GreaterEqual,
    BitOr,
    BitXor,
    BitAnd,
    ShiftLeft,
    ShiftRight,
    Add,
    Subtract,
    Multiply,
    Divide,
    Remainder,
    Not,
    Negate,
    Complement,
    Dereference,
    Member,
    PointerMember,
    Index,
};

/// The last Operator enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastOperator = Operator::Index;

/// Where an operator stands, and so how many operands it has.
enum class OperatorForm : uint8_t
{
    Infix,   ///< Between its two.
    Prefix,  ///< Before its only one.
    Postfix, ///< Behind its first; what else it needs follows it.
};

/// What an operator may not stand beside without parentheses.
enum class OperatorMixing : uint8_t
{
    Free,       ///< Anything goes.
    Comparison, ///< No operand is a Comparison or Bitwise.
    Bitwise,    ///< It is no operand of a Comparison.
};

/// What an operator may work on, with or without parentheses, as far as the text tells.
///
/// `!x` of an integer is `x == 0` in C and `~x` in Rust, so `flags & !MASK` means two things. Where
/// its truth alone is asked for it means one: Rust takes nothing but a bool there.
enum class OperatorOperands : uint8_t
{
    Numbers, ///< No string and no `!x`.
    Truths,  ///< Any `!x`, which is asked for its truth alone; no string.
    Ordered, ///< `!x` where x is a bool, which only the evaluator knows; no string.
    Equated, ///< As Ordered, and strings.
};

/// One row of OperatorTable.
struct OperatorRow
{
    Operator op;                                           ///< The operator; equal to the row's index.
    std::string_view text;                                 ///< How it is written.
    uint8_t precedence;                                    ///< The higher, the tighter it binds.
    OperatorForm form;                                     ///< Where it stands.
    OperatorMixing mixing = OperatorMixing::Free;          ///< What it refuses.
    OperatorOperands operands = OperatorOperands::Numbers; ///< What it works on.
};

/// The precedence of the operators that bind least.
inline constexpr auto LowestPrecedence = uint8_t { 1 };

/// Every operator, one row per Operator enumerator, in enumerator order. The infix ones group to the left.
/// The order is the one that C and Rust share; where they differ, `mixing` refuses.
inline constexpr auto OperatorTable = std::to_array<OperatorRow>({
    // clang-format off
    { .op = Operator::LogicalOr,     .text = "||", .precedence = 1,  .form = OperatorForm::Infix, .operands = OperatorOperands::Truths },
    { .op = Operator::LogicalAnd,    .text = "&&", .precedence = 2,  .form = OperatorForm::Infix, .operands = OperatorOperands::Truths },
    { .op = Operator::Equal,         .text = "==", .precedence = 3,  .form = OperatorForm::Infix, .mixing = OperatorMixing::Comparison, .operands = OperatorOperands::Equated },
    { .op = Operator::NotEqual,      .text = "!=", .precedence = 3,  .form = OperatorForm::Infix, .mixing = OperatorMixing::Comparison, .operands = OperatorOperands::Equated },
    { .op = Operator::Less,          .text = "<",  .precedence = 3,  .form = OperatorForm::Infix, .mixing = OperatorMixing::Comparison, .operands = OperatorOperands::Ordered },
    { .op = Operator::LessEqual,     .text = "<=", .precedence = 3,  .form = OperatorForm::Infix, .mixing = OperatorMixing::Comparison, .operands = OperatorOperands::Ordered },
    { .op = Operator::Greater,       .text = ">",  .precedence = 3,  .form = OperatorForm::Infix, .mixing = OperatorMixing::Comparison, .operands = OperatorOperands::Ordered },
    { .op = Operator::GreaterEqual,  .text = ">=", .precedence = 3,  .form = OperatorForm::Infix, .mixing = OperatorMixing::Comparison, .operands = OperatorOperands::Ordered },
    { .op = Operator::BitOr,         .text = "|",  .precedence = 4,  .form = OperatorForm::Infix, .mixing = OperatorMixing::Bitwise },
    { .op = Operator::BitXor,        .text = "^",  .precedence = 5,  .form = OperatorForm::Infix, .mixing = OperatorMixing::Bitwise },
    { .op = Operator::BitAnd,        .text = "&",  .precedence = 6,  .form = OperatorForm::Infix, .mixing = OperatorMixing::Bitwise },
    { .op = Operator::ShiftLeft,     .text = "<<", .precedence = 7,  .form = OperatorForm::Infix },
    { .op = Operator::ShiftRight,    .text = ">>", .precedence = 7,  .form = OperatorForm::Infix },
    { .op = Operator::Add,           .text = "+",  .precedence = 8,  .form = OperatorForm::Infix },
    { .op = Operator::Subtract,      .text = "-",  .precedence = 8,  .form = OperatorForm::Infix },
    { .op = Operator::Multiply,      .text = "*",  .precedence = 9,  .form = OperatorForm::Infix },
    { .op = Operator::Divide,        .text = "/",  .precedence = 9,  .form = OperatorForm::Infix },
    { .op = Operator::Remainder,     .text = "%",  .precedence = 9,  .form = OperatorForm::Infix },
    { .op = Operator::Not,           .text = "!",  .precedence = 10, .form = OperatorForm::Prefix, .operands = OperatorOperands::Truths },
    { .op = Operator::Negate,        .text = "-",  .precedence = 10, .form = OperatorForm::Prefix },
    { .op = Operator::Complement,    .text = "~",  .precedence = 10, .form = OperatorForm::Prefix },
    { .op = Operator::Dereference,   .text = "*",  .precedence = 10, .form = OperatorForm::Prefix },
    { .op = Operator::Member,        .text = ".",  .precedence = 11, .form = OperatorForm::Postfix },
    { .op = Operator::PointerMember, .text = "->", .precedence = 11, .form = OperatorForm::Postfix },
    { .op = Operator::Index,         .text = "[",  .precedence = 11, .form = OperatorForm::Postfix },
    // clang-format on
});

// As many rows as enumerators, whose operators only rise: each row is at its enumerator's index.
static_assert(OperatorTable.size() == static_cast<std::size_t>(std::to_underlying(LastOperator)) + 1
                  && std::ranges::adjacent_find(OperatorTable,
                                                std::ranges::greater_equal {},
                                                &OperatorRow::op)
                         == OperatorTable.end(),
              "OperatorTable must hold one row per Operator, at the index of its enumerator");

/// The row of an operator.
/// @param op The operator.
/// @return Its row.
[[nodiscard]] constexpr OperatorRow const& rowOf(Operator op) noexcept
{
    return OperatorTable[std::to_underlying(op)];
}

/// What people write that is no part of the language, by its text.
struct RefusedRow
{
    std::string_view text;    ///< How it is written.
    ExpressionErrorCode code; ///< What it is.
    std::string_view hint {}; ///< ExpressionError::detail.
};

/// Operators that are refused wherever they stand. An operator that is refused only where a value belongs is
/// in RefusedPrefixes.
inline constexpr auto RefusedOperators = std::to_array<RefusedRow>({
    { .text = "=", .code = ExpressionErrorCode::Assignment, .hint = "`==` compares" },
    { .text = "+=", .code = ExpressionErrorCode::Assignment },
    { .text = "-=", .code = ExpressionErrorCode::Assignment },
    { .text = "*=", .code = ExpressionErrorCode::Assignment },
    { .text = "/=", .code = ExpressionErrorCode::Assignment },
    { .text = "%=", .code = ExpressionErrorCode::Assignment },
    { .text = "&=", .code = ExpressionErrorCode::Assignment },
    { .text = "|=", .code = ExpressionErrorCode::Assignment },
    { .text = "^=", .code = ExpressionErrorCode::Assignment },
    { .text = "<<=", .code = ExpressionErrorCode::Assignment },
    { .text = ">>=", .code = ExpressionErrorCode::Assignment },
    { .text = "++", .code = ExpressionErrorCode::Increment },
    { .text = "--", .code = ExpressionErrorCode::Increment, .hint = "for two signs write `- -`" },
    { .text = "?", .code = ExpressionErrorCode::Conditional },
    { .text = ":", .code = ExpressionErrorCode::UnsupportedOperator },
    { .text = "::", .code = ExpressionErrorCode::StrayScope },
    { .text = ",", .code = ExpressionErrorCode::Comma },
    { .text = "===", .code = ExpressionErrorCode::UnsupportedOperator, .hint = "write `==`" },
    { .text = "!==", .code = ExpressionErrorCode::UnsupportedOperator, .hint = "write `!=`" },
    { .text = "<=>", .code = ExpressionErrorCode::UnsupportedOperator },
    { .text = "=>", .code = ExpressionErrorCode::UnsupportedOperator, .hint = "write `>=`" },
    { .text = "=<", .code = ExpressionErrorCode::UnsupportedOperator, .hint = "write `<=`" },
    { .text = "..", .code = ExpressionErrorCode::UnsupportedOperator, .hint = "there are no ranges" },
});

/// Infix operators that are refused where a value belongs.
inline constexpr auto RefusedPrefixes = std::to_array<RefusedRow>({
    { .text = "&", .code = ExpressionErrorCode::AddressOf },
    { .text = "+", .code = ExpressionErrorCode::UnsupportedOperator, .hint = "leave the sign out" },
});

/// Words that are no name of a variable.
inline constexpr auto RefusedWords = std::to_array<RefusedRow>({
    { .text = "sizeof", .code = ExpressionErrorCode::UnsupportedWord },
    { .text = "alignof", .code = ExpressionErrorCode::UnsupportedWord },
    { .text = "if", .code = ExpressionErrorCode::UnsupportedWord, .hint = "write the condition alone" },
    { .text = "while", .code = ExpressionErrorCode::UnsupportedWord, .hint = "write the condition alone" },
    { .text = "return", .code = ExpressionErrorCode::UnsupportedWord, .hint = "write the value alone" },
    { .text = "static_cast", .code = ExpressionErrorCode::Cast },
    { .text = "reinterpret_cast", .code = ExpressionErrorCode::Cast },
    { .text = "const_cast", .code = ExpressionErrorCode::Cast },
    { .text = "dynamic_cast", .code = ExpressionErrorCode::Cast },
});

/// Words that explain a missing operator when they stand behind a value. A variable may be called so.
inline constexpr auto WordsBehindValues = std::to_array<RefusedRow>({
    { .text = "and", .code = ExpressionErrorCode::MissingOperator, .hint = "write `&&`" },
    { .text = "or", .code = ExpressionErrorCode::MissingOperator, .hint = "write `||`" },
    { .text = "as", .code = ExpressionErrorCode::Cast },
});

/// Words that explain a missing operator when another value follows them. A variable may be called so.
inline constexpr auto WordsBeforeValues = std::to_array<RefusedRow>({
    { .text = "not", .code = ExpressionErrorCode::MissingOperator, .hint = "write `!`" },
    { .text = "const", .code = ExpressionErrorCode::Cast },
    { .text = "volatile", .code = ExpressionErrorCode::Cast },
    { .text = "struct", .code = ExpressionErrorCode::Cast },
    { .text = "class", .code = ExpressionErrorCode::Cast },
    { .text = "union", .code = ExpressionErrorCode::Cast },
    { .text = "enum", .code = ExpressionErrorCode::Cast },
    { .text = "unsigned", .code = ExpressionErrorCode::Cast },
    { .text = "signed", .code = ExpressionErrorCode::Cast },
    { .text = "long", .code = ExpressionErrorCode::Cast },
    { .text = "short", .code = ExpressionErrorCode::Cast },
});

} // namespace isoline::symbols::detail
