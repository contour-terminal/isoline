// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/text/TextError.hpp>
#include <isoline/wit/Tokens.hpp>
#include <isoline/wit/WitError.hpp>
#include <isoline/wit/WitLimits.hpp>

namespace isoline::wit
{

/// Splits a WIT source into tokens (WIT.md, "Lexical structure"), skipping white space and comments
/// but keeping doc comments.
///
/// It keeps no state but its place in the source and the position of that place, so nested block
/// comments are counted, never recursed into, and positions cost one pass over the source in all.
class Lexer
{
  public:
    /// Builds a lexer of @p source, which it checks first: its size, and that it is UTF-8.
    /// @param file The file name errors report; copied.
    /// @param source The text to lex; it must outlive the lexer and the tokens it returns.
    /// @param limits The caps on what the source may cost; of them, the source size and the token
    ///               length concern the lexer.
    /// @return The lexer, or SourceTooLarge when @p source exceeds WitLimits::maxSourceBytes, or
    ///         InvalidUtf8 at the first byte that is not UTF-8.
    [[nodiscard]] static WitResult<Lexer> create(std::string_view file,
                                                 std::string_view source,
                                                 WitLimits const& limits);

    /// Reads the next token.
    /// @param mode Version where the grammar has a version: the next token is then one Version.
    /// @return The token, End once the source is read (and on every call after), or the error at the
    ///         first character that is not part of a valid token.
    [[nodiscard]] WitResult<Token> next(LexMode mode = LexMode::Ordinary);

    /// The position of a byte offset of the source. Positions are computed forwards from the last one,
    /// so that those of a pass over the source cost one pass in all; an offset before the last is
    /// computed from the start.
    /// @param offset The byte offset.
    /// @return Its line, column and offset.
    [[nodiscard]] text::SourcePosition positionOf(std::size_t offset);

    /// An error at a byte offset of the source.
    /// @param code What went wrong.
    /// @param offset Where.
    /// @param subject What it names; empty for nothing.
    /// @return The error, with this lexer's file and the offset's position.
    [[nodiscard]] WitError errorAt(WitErrorCode code, std::size_t offset, std::string subject = {});

  private:
    Lexer(std::string file, std::string_view source, std::size_t maxTokenBytes):
        _file { std::move(file) }, _source { source }, _maxTokenBytes { maxTokenBytes }
    {
    }

    /// Skips white space and comments, but not doc comments.
    /// @return Nothing, or UnterminatedComment.
    [[nodiscard]] WitResult<void> skipTrivia();

    /// Skips a block comment and the comments nested in it, from its `/*` to its `*/`: counted, never
    /// recursed into.
    /// @return Nothing, or UnterminatedComment at its `/*`.
    [[nodiscard]] WitResult<void> skipBlockComment();

    /// Reads a label from the current offset: a keyword or an identifier.
    /// @param start The offset of the token, which is the `%` of an explicit identifier.
    /// @param kind Identifier, or ExplicitIdentifier when the label follows a `%`.
    /// @return The token, or InvalidIdentifier or IdentifierTooLong.
    [[nodiscard]] WitResult<Token> readLabel(std::size_t start, TokenKind kind);

    /// Reads a Version token from the current offset.
    /// @return The token, or InvalidVersion when no SemVer character follows.
    [[nodiscard]] WitResult<Token> readVersion();

    /// Builds a token of the source's bytes from @p start to the current offset.
    [[nodiscard]] Token tokenFrom(TokenKind kind, std::size_t start, std::size_t textStart);

    std::string _file;                     ///< The file name errors report.
    std::string_view _source;              ///< The text being lexed.
    std::size_t _maxTokenBytes;            ///< WitLimits::maxIdentifierBytes.
    std::size_t _offset = 0;               ///< The offset of the next byte to read.
    text::SourcePosition _lastPosition {}; ///< The last position computed; positions only move forwards.
};

} // namespace isoline::wit
