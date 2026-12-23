// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace isoline::symbols
{

namespace detail
{
    struct ExpressionTree;
}

/// The most bytes the text of an Expression may have.
inline constexpr auto MaxExpressionBytes = std::size_t { 4096 };

/// How deep an Expression may be: how many of its operators work on each other's results, and how many
/// brackets and prefix operators are open at one place.
inline constexpr auto MaxExpressionDepth = uint32_t { 64 };

/// Why a text is no expression.
///
/// The enumerators are the rows of ExpressionErrorTable, in the same order; adding an error is adding an
/// enumerator here and a row there.
enum class ExpressionErrorCode : uint8_t
{
    Empty,
    TooLong,
    TooDeep,
    InvalidUtf8,
    UnknownCharacter,
    InvalidNumber,
    NumberTooLarge,
    InvalidCharacter,
    InvalidEscape,
    UnclosedQuote,
    MissingOperand,
    MissingOperator,
    MissingName,
    UnclosedBracket,
    UnopenedBracket,
    /// The brace that ends an expression in a longer text is missing.
    MissingBrace,
    /// `&`, `^` or `|` beside a comparison, which C and Rust read differently.
    MixedBitwise,
    ChainedComparison,
    MisplacedString,
    /// `!x` as a number, which is `x == 0` in C and `~x` in Rust.
    MisplacedNot,
    Assignment,
    Increment,
    Conditional,
    Comma,
    Call,
    Cast,
    AddressOf,
    TemplateArguments,
    /// A `::` that joins no two names.
    StrayScope,
    UnsupportedOperator,
    UnsupportedWord,
    // From here on, what only shows when the expression is evaluated.
    DivisionByZero,
    ShiftOutOfRange,
    /// An operator for integers, and a real number or a pointer.
    NeedsInteger,
    PointerArithmetic,
    /// A division of a negative number and an unsigned one.
    MixedSigns,
    /// A pointer compared with a negative number.
    NegativeAddress,
};

/// The last ExpressionErrorCode enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastExpressionErrorCode = ExpressionErrorCode::NegativeAddress;

/// One row of ExpressionErrorTable: an error and what to tell a person about it.
struct ExpressionErrorRow
{
    ExpressionErrorCode code; ///< The error this row describes; equal to the row's index.
    std::string_view message; ///< What is wrong, without the place.
};

/// Every error, one row per ExpressionErrorCode enumerator, in enumerator order.
inline constexpr auto ExpressionErrorTable = std::to_array<ExpressionErrorRow>({
    { .code = ExpressionErrorCode::Empty, .message = "there is no expression" },
    { .code = ExpressionErrorCode::TooLong, .message = "the expression is too long" },
    { .code = ExpressionErrorCode::TooDeep, .message = "the expression is too deep" },
    { .code = ExpressionErrorCode::InvalidUtf8, .message = "malformed UTF-8" },
    { .code = ExpressionErrorCode::UnknownCharacter, .message = "unexpected character" },
    { .code = ExpressionErrorCode::InvalidNumber, .message = "malformed number" },
    { .code = ExpressionErrorCode::NumberTooLarge, .message = "the number is too large" },
    { .code = ExpressionErrorCode::InvalidCharacter, .message = "single quotes hold exactly one character" },
    { .code = ExpressionErrorCode::InvalidEscape, .message = "unknown or malformed escape" },
    { .code = ExpressionErrorCode::UnclosedQuote, .message = "the closing quote is missing" },
    { .code = ExpressionErrorCode::MissingOperand, .message = "a value is missing here" },
    { .code = ExpressionErrorCode::MissingOperator, .message = "an operator is missing here" },
    { .code = ExpressionErrorCode::MissingName, .message = "the name of a member is missing here" },
    { .code = ExpressionErrorCode::UnclosedBracket, .message = "the bracket is never closed" },
    { .code = ExpressionErrorCode::UnopenedBracket, .message = "the bracket closes none that is open" },
    { .code = ExpressionErrorCode::MissingBrace, .message = "the closing `}` is missing" },
    { .code = ExpressionErrorCode::MixedBitwise,
      .message = "C and Rust read this differently, put parentheses around the part you mean" },
    { .code = ExpressionErrorCode::ChainedComparison, .message = "comparisons cannot be chained" },
    { .code = ExpressionErrorCode::MisplacedString,
      .message = "a string can only be compared by `==` and `!=`, or be a key in `[]`" },
    { .code = ExpressionErrorCode::MisplacedNot, .message = "C and Rust read `!` of a number differently" },
    { .code = ExpressionErrorCode::Assignment, .message = "assignments are not supported" },
    { .code = ExpressionErrorCode::Increment, .message = "`++` and `--` are not supported" },
    { .code = ExpressionErrorCode::Conditional, .message = "`?:` is not supported" },
    { .code = ExpressionErrorCode::Comma, .message = "`,` is not supported" },
    { .code = ExpressionErrorCode::Call, .message = "calls are not supported" },
    { .code = ExpressionErrorCode::Cast, .message = "types and casts are not supported" },
    { .code = ExpressionErrorCode::AddressOf, .message = "taking an address with `&` is not supported" },
    { .code = ExpressionErrorCode::TemplateArguments,
      .message = "template arguments are not supported, `<` and `>` compare" },
    { .code = ExpressionErrorCode::StrayScope, .message = "`::` stands between two names, without blanks" },
    { .code = ExpressionErrorCode::UnsupportedOperator, .message = "this operator is not supported" },
    { .code = ExpressionErrorCode::UnsupportedWord, .message = "this keyword is not supported" },
    { .code = ExpressionErrorCode::DivisionByZero, .message = "division by zero" },
    { .code = ExpressionErrorCode::ShiftOutOfRange, .message = "a shift is by 0 to 63 bits" },
    { .code = ExpressionErrorCode::NeedsInteger, .message = "this operator works on integers only" },
    { .code = ExpressionErrorCode::PointerArithmetic, .message = "arithmetic on pointers is not supported" },
    { .code = ExpressionErrorCode::MixedSigns,
      .message = "a negative number and an unsigned one cannot be divided" },
    { .code = ExpressionErrorCode::NegativeAddress, .message = "an address is never negative" },
});

// As many rows as enumerators, whose codes only rise: each row is at its enumerator's index.
static_assert(
    ExpressionErrorTable.size() == static_cast<std::size_t>(std::to_underlying(LastExpressionErrorCode)) + 1
        && std::ranges::adjacent_find(ExpressionErrorTable,
                                      std::ranges::greater_equal {},
                                      &ExpressionErrorRow::code)
               == ExpressionErrorTable.end(),
    "ExpressionErrorTable must hold one row per ExpressionErrorCode, at the index of its enumerator");

/// What is wrong with an expression, and where.
struct ExpressionError
{
    ExpressionErrorCode code = ExpressionErrorCode::Empty; ///< What is wrong.
    uint32_t offset = 0;                                   ///< The first byte of the text it is about.
    uint32_t length = 0; ///< How many bytes it is about; 0 where something is missing.

    /// What to write instead, or more about what is wrong, for a person; empty if there is nothing to say.
    /// It is valid UTF-8 without control characters, whatever the text.
    std::string detail {};

    /// Equal when all are.
    [[nodiscard]] bool operator==(ExpressionError const&) const = default;
};

/// Describes a failure for a person.
/// @param error The failure.
/// @param text The text that was read, of which the error is.
/// @return Its place, its message and its detail: "column 3: assignments are not supported: `==` compares".
///         The column counts characters of Unicode, from 1.
[[nodiscard]] std::string describe(ExpressionError const& error, std::string_view text);

/// An expression over the variables of a frame, as a person writes one for a breakpoint's condition or a
/// watch: `a.b[3] > 5 && *p == 2`. It runs none of the guest's code and changes nothing.
///
/// Its operators are those that C, C++ and Rust share, in the order that these agree on. Where they do not,
/// at `&`, `^` or `|` beside a comparison, it asks for parentheses: `(flags & 4) == 0`. A `!x` that is not
/// asked for its truth alone, as in `flags & !4`, is refused: it is `4 == 0` in C and `~4` in Rust.
///
/// Copies are the same expression and share its memory. One that was moved from can only be assigned to or
/// destroyed.
class Expression
{
  public:
    /// Reads an expression.
    /// @param text The text, of which a copy is kept. Any bytes are safe.
    /// @return The expression, or the first thing wrong with the text.
    [[nodiscard]] static std::expected<Expression, ExpressionError> parse(std::string_view text);

    /// Reads an expression in a longer text, such as a log message, `x is {x}`, where a brace ends it. A
    /// brace in a string or a character does not.
    /// @param text The text from behind the opening brace on; what follows the closing one may be anything.
    /// @return The expression, whose text() is all before the closing brace: `text[text().size()]` is that
    ///         brace. Or the first thing wrong, with its place in @p text.
    [[nodiscard]] static std::expected<Expression, ExpressionError> parseBraced(std::string_view text);

    /// The text it was read from.
    /// @return A view that is good as long as the expression or a copy of it lives.
    [[nodiscard]] std::string_view text() const noexcept;

  private:
    explicit Expression(std::shared_ptr<detail::ExpressionTree const> tree) noexcept;

    std::shared_ptr<detail::ExpressionTree const> _tree; ///< Null only after a move.
};

} // namespace isoline::symbols
