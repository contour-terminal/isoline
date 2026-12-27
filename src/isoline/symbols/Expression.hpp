// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/symbols/SymbolSource.hpp>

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
    /// A `::` that neither joins two names nor begins one.
    StrayScope,
    UnsupportedOperator,
    UnsupportedWord,
    // From here on, what only shows when the expression is evaluated.
    DivisionByZero,
    ShiftOutOfRange,
    /// An operator for integers, and a real number or a pointer.
    NeedsInteger,
    PointerArithmetic,
    /// A signed result that its type does not hold: C has none for it, and Rust panics.
    Overflow,
    /// An operator that computes, and an integer of 128 bits.
    WideNumber,
    /// A pointer compared with a negative number.
    NegativeAddress,
    /// Code whose language is not known, and a condition that is true in one language and false in another.
    LanguagesDiffer,
    /// Rust: two numbers of different types, or an operator that a type has not.
    MixedTypes,
    /// Rust: a number where only a `bool` can hold.
    NoTruth,
    /// Rust: a reference or a `Box`, where only what it leads to is a number.
    Reference,
    /// Rust: a pointer of which the debug information does not tell whether it is a reference.
    UnknownPointer,
    /// Rust: an object that a formatter shows as a pointer, where a number is needed.
    HeldPointer,
    UnknownName,
    UnknownMember,
    UnknownElement,
    /// A `*` before what is no pointer.
    NoPointer,
    /// A pointer that is null or cannot be read, and has to be followed.
    NoTarget,
    /// A structure, or a value that cannot be read, where a number is needed.
    NoNumber,
    /// A string compared with what is none.
    NoString,
    /// A string compared with an enumerator, that names none of its type.
    UnknownEnumerator,
    /// Two strings that are alike as far as the longer one was read.
    StringTooLong,
    /// Nobody waits for the result any more: NameWalk::isGivenUp().
    GivenUp,
};

/// The last ExpressionErrorCode enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastExpressionErrorCode = ExpressionErrorCode::GivenUp;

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
    { .code = ExpressionErrorCode::MisplacedNot,
      .message = "C and Rust read `!` of a number differently, and the language of the code is not known" },
    { .code = ExpressionErrorCode::Assignment, .message = "assignments are not supported" },
    { .code = ExpressionErrorCode::Increment, .message = "`++` and `--` are not supported" },
    { .code = ExpressionErrorCode::Conditional, .message = "`?:` is not supported" },
    { .code = ExpressionErrorCode::Comma, .message = "`,` is not supported" },
    { .code = ExpressionErrorCode::Call, .message = "calls are not supported" },
    { .code = ExpressionErrorCode::Cast, .message = "types and casts are not supported" },
    { .code = ExpressionErrorCode::AddressOf, .message = "taking an address with `&` is not supported" },
    { .code = ExpressionErrorCode::TemplateArguments,
      .message = "template arguments are not supported, `<` and `>` compare" },
    { .code = ExpressionErrorCode::StrayScope,
      .message = "`::` stands before a name or between two, without blanks" },
    { .code = ExpressionErrorCode::UnsupportedOperator, .message = "this operator is not supported" },
    { .code = ExpressionErrorCode::UnsupportedWord, .message = "this keyword is not supported" },
    { .code = ExpressionErrorCode::DivisionByZero, .message = "division by zero" },
    { .code = ExpressionErrorCode::ShiftOutOfRange,
      .message = "a shift is by fewer bits than the number has" },
    { .code = ExpressionErrorCode::NeedsInteger, .message = "this operator works on integers only" },
    { .code = ExpressionErrorCode::PointerArithmetic, .message = "arithmetic on pointers is not supported" },
    { .code = ExpressionErrorCode::Overflow, .message = "the result is too large for its type" },
    { .code = ExpressionErrorCode::WideNumber, .message = "integers of 128 bits can only be compared" },
    { .code = ExpressionErrorCode::NegativeAddress, .message = "an address is never negative" },
    { .code = ExpressionErrorCode::LanguagesDiffer,
      .message = "languages do not agree on this, and that of the code is not known" },
    { .code = ExpressionErrorCode::MixedTypes, .message = "the types do not fit in Rust" },
    { .code = ExpressionErrorCode::NoTruth, .message = "only a `bool` is true or false in Rust" },
    { .code = ExpressionErrorCode::Reference, .message = "in Rust a reference is not what it leads to" },
    { .code = ExpressionErrorCode::UnknownPointer,
      .message = "the debug information does not tell whether this is a reference" },
    { .code = ExpressionErrorCode::HeldPointer,
      .message = "whether this compares by address or by value is not known" },
    { .code = ExpressionErrorCode::UnknownName, .message = "no such name was found" },
    { .code = ExpressionErrorCode::UnknownMember, .message = "no such member was found" },
    { .code = ExpressionErrorCode::UnknownElement, .message = "no such element was found" },
    { .code = ExpressionErrorCode::NoPointer, .message = "`*` follows pointers only" },
    { .code = ExpressionErrorCode::NoTarget, .message = "the pointer cannot be followed" },
    { .code = ExpressionErrorCode::NoNumber, .message = "this is no number" },
    { .code = ExpressionErrorCode::NoString, .message = "this cannot be compared with a string" },
    { .code = ExpressionErrorCode::UnknownEnumerator, .message = "no such enumerator of its type was found" },
    { .code = ExpressionErrorCode::StringTooLong, .message = "the string is too long to compare" },
    { .code = ExpressionErrorCode::GivenUp, .message = "the evaluation was given up" },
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

/// What a name in an expression means, as ISymbolSource::lookup() tells it.
using NameLookup = std::function<Lookup(std::string_view name, NameWalk& walk)>;

/// What an expression is at a stop. It is good as long as a Value is.
class ExpressionResult
{
  public:
    /// The guest's value that the expression leads to, with its type and its children.
    /// @return It; nothing for a number that was computed.
    [[nodiscard]] std::optional<Value> const& value() const noexcept { return _value; }

    /// The result for a person. A value's text is read from the guest when it is asked for.
    /// @return The value's text, or the number.
    [[nodiscard]] std::string text() const { return _value ? _value->text() : _text; }

    /// Why a name in the expression may mean another variable than the one that was used.
    /// @return A sentence for a person, valid UTF-8; empty where there is no doubt.
    [[nodiscard]] std::string const& doubt() const noexcept { return _doubt; }

    /// Whether it holds as a condition: a number other than 0 does.
    /// @return Whether it does; or why this is not known, for a person: there is a doubt(), or it is no
    ///         number. A breakpoint stops for that, as one that is missed is worse.
    [[nodiscard]] std::expected<bool, std::string> holds() const;

    /// A result, from what evaluated the expression.
    /// @param value value().
    /// @param text The number's text, where there is no value.
    /// @param truth Whether it counts as true, or why that is not known; no words where it is no number.
    /// @param doubt doubt().
    ExpressionResult(std::optional<Value> value,
                     std::string text,
                     std::expected<bool, std::string> truth,
                     std::string doubt);

  private:
    std::optional<Value> _value;
    std::string _text;
    std::expected<bool, std::string> _truth;
    std::string _doubt;
};

/// An expression over the variables of a frame, as a person writes one for a breakpoint's condition or a
/// watch: `a.b[3] > 5 && *p == 2`. It runs none of the guest's code and changes nothing.
///
/// Its operators are those that C, C++ and Rust share, in the order that these agree on. Where they do not,
/// at `&`, `^` or `|` beside a comparison, it asks for parentheses: `(flags & 4) == 0`.
///
/// A name that begins with `::` is one of the global scope, as in C++: `::count` is the global that a nearer
/// `count` hides.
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

    /// Evaluates it where a frame stands.
    ///
    /// Numbers behave as in the language of the frame (ISymbolSource::languageOf()), so that an expression
    /// says what the program says.
    ///
    /// In C each integer has 32 or 64 bits and a sign, one that is narrower is an `int`, a literal has the
    /// type C gives it, and both sides of an operator are converted as C does: `size == -1` is true for the
    /// largest unsigned size, and `i < size` is false for an i of -1. An unsigned result wraps.
    ///
    /// In Rust each integer keeps its own type, a literal has that of what it is computed with, and two types
    /// are not mixed. `!x` is Rust's there, also of an integer. Two references or boxes are compared by what
    /// they lead to, numbers or strings, and `*const T` and `*mut T` by their addresses.
    ///
    /// A result that has no meaning in the language, such as a signed one that is too large, is an error.
    /// So is all but a comparison of an integer of 128 bits. Where the language is not known it is taken for
    /// C, and a comparison on which Rust or the plain values disagree is an error, as is a `!x` that is not
    /// asked for its truth alone: in `flags & !4` it is `4 == 0` in C and `~4` in Rust.
    ///
    /// `!x` of a number is whether it is 0 in all but Rust, also as the whole expression: a watch on `!5`
    /// shows true or false. `&&` and `||` leave out their right side where the left one decides.
    ///
    /// Its walks for names are bounded all together. A name that was not found within the bound is an error
    /// that says so.
    /// @param source The source of the frame's module.
    /// @param frame The frame, as ISymbolSource::stack() gave it.
    /// @param guest What to read it through, as for ISymbolSource::variables().
    /// @param walk What it may take, and when to give up.
    /// @return The result, or the first thing that has none, with its place in text().
    [[nodiscard]] std::expected<ExpressionResult, ExpressionError> evaluate(
        ISymbolSource& source,
        LogicalFrame const& frame,
        IGuest& guest,
        NameWalk walk = NameWalk { MostSearchedInExpression }) const;

    /// Evaluates it with names of the caller's.
    /// @param lookup What a name in it means, as ISymbolSource::lookup() would tell it. It is called while
    ///               this runs alone.
    /// @param language The language that its numbers behave as in.
    /// @param addressBits ISymbolSource::addressBits().
    /// @param walk What it may take, and when to give up; @p lookup is handed it.
    /// @return As the other.
    [[nodiscard]] std::expected<ExpressionResult, ExpressionError> evaluate(
        NameLookup const& lookup,
        SourceLanguage language,
        uint32_t addressBits,
        NameWalk walk = NameWalk { MostSearchedInExpression }) const;

    /// The text it was read from.
    /// @return A view that is good as long as the expression or a copy of it lives.
    [[nodiscard]] std::string_view text() const noexcept;

  private:
    explicit Expression(std::shared_ptr<detail::ExpressionTree const> tree) noexcept;

    std::shared_ptr<detail::ExpressionTree const> _tree; ///< Null only after a move.
};

} // namespace isoline::symbols
