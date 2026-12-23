// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

#include <isoline/text/TextError.hpp>

namespace isoline::wit
{

/// What a token of WIT is (WIT.md, "Lexical structure").
enum class TokenKind : uint8_t
{
    Identifier,         ///< A kebab-case label that is no keyword.
    ExplicitIdentifier, ///< A label written `%label`; the token's text is the label, without the `%`.
    Integer,            ///< A run of decimal digits.
    Version,            ///< A SemVer text, lexed only where the parser asks for one (LexMode::Version).
    DocComment,         ///< A `///` line or a `/** */` block; the text is what follows its opening.
    Keyword,            ///< A label that is one of KeywordRows.
    Punctuation,        ///< One of PunctuationRows.
    End,                ///< The end of the source.
};

/// One token: its kind, its text in the source, and where it starts.
struct Token
{
    TokenKind kind = TokenKind::End; ///< What the token is.
    std::string_view text;           ///< Its text: a view into the source the lexer was given.
    text::SourcePosition position;   ///< Where its first byte is.
};

/// One keyword of WIT: a label that cannot be an identifier unless written with `%`.
struct KeywordRow
{
    std::string_view spelling; ///< The keyword.
};

/// The keywords of WIT: WIT.md's at the component model pin, and `error-context`, which wit-parser
/// (the oracle) reserves too.
inline constexpr auto KeywordRows = std::to_array<KeywordRow>({
    { "as" },       { "async" },         { "bool" },   { "borrow" }, { "char" },    { "constructor" },
    { "enum" },     { "error-context" }, { "export" }, { "f32" },    { "f64" },     { "flags" },
    { "from" },     { "func" },          { "future" }, { "import" }, { "include" }, { "interface" },
    { "list" },     { "map" },           { "option" }, { "own" },    { "package" }, { "record" },
    { "resource" }, { "result" },        { "s16" },    { "s32" },    { "s64" },     { "s8" },
    { "static" },   { "stream" },        { "string" }, { "tuple" },  { "type" },    { "u16" },
    { "u32" },      { "u64" },           { "u8" },     { "use" },    { "variant" }, { "with" },
    { "world" },
});

/// One punctuation token of WIT.
struct PunctuationRow
{
    std::string_view spelling; ///< The token; longer spellings first where one prefixes another.
};

/// The punctuation of WIT (WIT.md's operators, and `_`, the absent ok type of `result<_, E>`), longest
/// first so that `->` is matched before any one-character row.
inline constexpr auto PunctuationRows = std::to_array<PunctuationRow>({
    { "->" },
    { "{" },
    { "}" },
    { "(" },
    { ")" },
    { "<" },
    { ">" },
    { "," },
    { ";" },
    { ":" },
    { "=" },
    { "." },
    { "/" },
    { "@" },
    { "*" },
    { "_" },
});

/// Whether a label is a keyword.
/// @param text The label.
/// @return Whether a row of KeywordRows spells it.
[[nodiscard]] constexpr bool isKeyword(std::string_view text) noexcept
{
    return std::ranges::any_of(KeywordRows, [text](KeywordRow const& row) { return row.spelling == text; });
}

/// How the lexer reads the next token. WIT's versions have no token of their own: `0.3.0-rc-2025-09-16`
/// is neither a label nor an integer, so the parser asks for a Version where its grammar has one, right
/// after the `@` of a package name and after `version =` in a gate.
enum class LexMode : uint8_t
{
    Ordinary, ///< Every token but Version.
    Version,  ///< A Version token: the longest run of SemVer characters, `[0-9A-Za-z.+-]`.
};

} // namespace isoline::wit
