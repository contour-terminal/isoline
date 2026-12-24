// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <variant>

#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/detail/ExpressionTree.hpp>

namespace isoline::symbols::detail
{

/// What a token is.
enum class TokenKind : uint8_t
{
    End,     ///< There are no more.
    Name,    ///< A name, or several joined by `::`, which may begin with one. Words such as `true` are names
             ///< here, and so is the number behind a `.`.
    Literal, ///< A number, a character or a string.
    Symbol,  ///< An operator of OperatorTable or a bracket.
};

/// Whether an integer's size alone made it unsigned.
enum class IntegerSize : uint8_t
{
    Usual,
    BeyondSigned, ///< It has no suffix and is above the largest int64_t, so a `-` before it needs care.
};

/// What ends an expression.
enum class ExpressionEnd : uint8_t
{
    Text,  ///< The end of the text.
    Brace, ///< A `}` where a token may begin.
};

/// A token of an expression.
struct Token
{
    TokenKind kind = TokenKind::End;                                          ///< What it is.
    TextRange range {};                                                       ///< Where it is.
    std::string_view text {};                                                 ///< Its text.
    std::variant<std::monostate, IntegerNode, RealNode, StringNode> value {}; ///< Of a Literal.
    IntegerSize size = IntegerSize::Usual;                                    ///< Of an IntegerNode.

    /// Whether it is a certain operator or bracket.
    /// @param symbol The symbol's text.
    /// @return true if it is.
    [[nodiscard]] bool is(std::string_view symbol) const noexcept
    {
        return kind == TokenKind::Symbol && text == symbol;
    }
};

/// A part of an expression as an error quotes it, in backquotes.
/// @param text The part.
/// @return It on one line, without control characters, and cut if it is long.
[[nodiscard]] std::string inBackquotes(std::string_view text);

/// Makes the error for something wrong with a part of the text.
/// @param code What is wrong.
/// @param range The part.
/// @param detail ExpressionError::detail.
/// @return The error.
[[nodiscard]] std::unexpected<ExpressionError> failure(ExpressionErrorCode code,
                                                       TextRange range,
                                                       std::string detail = {});

/// Takes the text of an expression apart into its tokens.
class ExpressionTokens
{
  public:
    /// Begins at the start of a text.
    /// @param text The text, valid UTF-8 of at most MaxExpressionBytes, which outlives this and the tokens.
    /// @param end What gives TokenKind::End, beside the end of the text.
    ExpressionTokens(std::string_view text, ExpressionEnd end) noexcept: _text { text }, _end { end } {}

    /// Reads the next token.
    /// @param previous The token before it, by which some errors say more; an End at the start.
    /// @return The token; an error for what is none, and for the operators that are refused.
    [[nodiscard]] std::expected<Token, ExpressionError> next(Token const& previous);

  private:
    using Result = std::expected<Token, ExpressionError>;

    [[nodiscard]] std::string_view rest() const noexcept { return _text.substr(_position); }
    [[nodiscard]] TextRange rangeFrom(std::size_t begin) const noexcept;
    [[nodiscard]] TextRange here(std::size_t length) const noexcept;
    [[nodiscard]] Token tokenFrom(TokenKind kind, std::size_t begin) const noexcept;

    void skipBlanks() noexcept;
    /// Refuses a character that cannot be seen, or that looks like a blank and is none.
    [[nodiscard]] Result refuseInvisible() const;
    [[nodiscard]] Result readName();

    /// Whether a name begins here with a `::`, which stands for the global scope.
    /// @param previous The token before it.
    [[nodiscard]] bool isGlobalName(Token const& previous) const noexcept;
    [[nodiscard]] Result readSymbol(Token const& previous);
    [[nodiscard]] Result readNumber();
    /// Reads the number of a tuple's member. In `t.0.1` there are two, and no `0.1`.
    [[nodiscard]] Result readTupleMember();
    [[nodiscard]] Result readInteger(std::size_t begin, std::string const& digits, int base);
    [[nodiscard]] Result readReal(std::size_t begin, std::string const& digits);
    [[nodiscard]] Result readCharacter();
    [[nodiscard]] Result readString();
    /// Reads digits, and the separators between them, which it leaves out.
    [[nodiscard]] std::string readDigits(int base);
    /// Reads what stands behind a number without a blank.
    [[nodiscard]] std::string_view readSuffix() noexcept;
    /// Reads an escape, from its backslash on.
    [[nodiscard]] std::expected<char32_t, ExpressionError> readEscape();
    /// Reads the digits of `\u{…}`, from the brace on. @p begin is where the backslash is.
    [[nodiscard]] std::expected<char32_t, ExpressionError> readCodePoint(std::size_t begin);

    std::string_view _text;
    ExpressionEnd _end;
    std::size_t _position = 0;
};

} // namespace isoline::symbols::detail
