// SPDX-License-Identifier: Apache-2.0
#include <isoline/wit/Lexer.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/text/TextError.hpp>
#include <isoline/wit/Tokens.hpp>
#include <isoline/wit/WitError.hpp>
#include <isoline/wit/WitLimits.hpp>

namespace isoline::wit
{

namespace
{

    /// What a byte is to the lexer at the start of a token.
    enum class CharacterClass : uint8_t
    {
        Other,       ///< No token starts with it: InvalidCharacter.
        Space,       ///< White space: space, tab, line feed, carriage return.
        Lower,       ///< `a`–`z`: a label starts.
        Upper,       ///< `A`–`Z`: a label starts.
        Digit,       ///< `0`–`9`: an integer starts.
        Percent,     ///< `%`: an explicit identifier starts.
        Slash,       ///< `/`: a comment, a doc comment, or the punctuation `/`.
        Minus,       ///< `-`: `->`, or a label missing its first word.
        Punctuation, ///< A one-character row of PunctuationRows.
    };

    /// The class of every byte, as a table, so that classifying is one load.
    constexpr auto CharacterClasses = [] {
        auto table = std::array<CharacterClass, 256> {};
        auto const set = [&table](std::string_view characters, CharacterClass characterClass) {
            for (auto const character: characters)
                table[static_cast<uint8_t>(character)] = characterClass;
        };
        set(" \t\n\r", CharacterClass::Space);
        set("abcdefghijklmnopqrstuvwxyz", CharacterClass::Lower);
        set("ABCDEFGHIJKLMNOPQRSTUVWXYZ", CharacterClass::Upper);
        set("0123456789", CharacterClass::Digit);
        set("%", CharacterClass::Percent);
        set("/", CharacterClass::Slash);
        set("-", CharacterClass::Minus);
        for (auto const& row: PunctuationRows)
            if (row.spelling.size() == 1 && row.spelling != "/")
                set(row.spelling, CharacterClass::Punctuation);
        return table;
    }();

    [[nodiscard]] constexpr CharacterClass classOf(char character) noexcept
    {
        return CharacterClasses[static_cast<uint8_t>(character)];
    }

    /// Whether a byte continues a label: a letter, a digit or `-`.
    [[nodiscard]] constexpr bool continuesLabel(char character) noexcept
    {
        auto const characterClass = classOf(character);
        return characterClass == CharacterClass::Lower || characterClass == CharacterClass::Upper
               || characterClass == CharacterClass::Digit || characterClass == CharacterClass::Minus;
    }

    /// Whether a byte is a SemVer character: a letter, a digit, `.`, `+` or `-`.
    [[nodiscard]] constexpr bool isVersionCharacter(char character) noexcept
    {
        return continuesLabel(character) || character == '.' || character == '+';
    }

    /// Whether a label follows WIT's grammar (Explainer.md's `label`, as wit-parser validates it): words
    /// separated by single `-`, each all lowercase or all uppercase, with digits anywhere but at the
    /// start of the first word.
    /// @param label The label, without a `%`.
    /// @return Whether it is valid.
    [[nodiscard]] constexpr bool isValidLabel(std::string_view label) noexcept
    {
        if (label.empty() || classOf(label.front()) == CharacterClass::Digit)
            return false;
        enum class Case : uint8_t
        {
            Undecided,
            Lower,
            Upper,
        };
        auto wordCase = Case::Undecided;
        auto wordLength = std::size_t { 0 };
        for (auto const character: label)
        {
            auto const characterClass = classOf(character);
            if (characterClass == CharacterClass::Minus)
            {
                if (wordLength == 0)
                    return false;
                wordCase = Case::Undecided;
                wordLength = 0;
                continue;
            }
            ++wordLength;
            if (characterClass == CharacterClass::Digit)
                continue;
            auto const characterCase = characterClass == CharacterClass::Lower ? Case::Lower : Case::Upper;
            if (wordCase != Case::Undecided && wordCase != characterCase)
                return false;
            wordCase = characterCase;
        }
        return wordLength != 0;
    }

    /// The length of the UTF-8 sequence starting at @p offset (RFC 3629: no overlong form, no surrogate,
    /// nothing above U+10FFFF).
    /// @return Its length in bytes, or 0 when the bytes there are no UTF-8.
    [[nodiscard]] std::size_t utf8SequenceLength(std::string_view source, std::size_t offset) noexcept
    {
        auto const byteAt = [source](std::size_t index) {
            return static_cast<uint8_t>(source[index]);
        };
        auto const lead = byteAt(offset);
        if (lead < 0x80)
            return 1;
        struct Form
        {
            uint8_t leadLow;
            uint8_t leadHigh;
            uint8_t secondLow;
            uint8_t secondHigh;
            std::size_t length;
        };
        // RFC 3629's table of well-formed sequences: the lead byte's range decides the second byte's.
        static constexpr auto Forms = std::to_array<Form>({
            { 0xC2, 0xDF, 0x80, 0xBF, 2 },
            { 0xE0, 0xE0, 0xA0, 0xBF, 3 },
            { 0xE1, 0xEC, 0x80, 0xBF, 3 },
            { 0xED, 0xED, 0x80, 0x9F, 3 },
            { 0xEE, 0xEF, 0x80, 0xBF, 3 },
            { 0xF0, 0xF0, 0x90, 0xBF, 4 },
            { 0xF1, 0xF3, 0x80, 0xBF, 4 },
            { 0xF4, 0xF4, 0x80, 0x8F, 4 },
        });
        auto const form = std::ranges::find_if(
            Forms, [lead](Form const& row) { return row.leadLow <= lead && lead <= row.leadHigh; });
        if (form == Forms.end() || offset + form->length > source.size())
            return 0;
        auto const second = byteAt(offset + 1);
        if (second < form->secondLow || second > form->secondHigh)
            return 0;
        for (auto const index: std::views::iota(offset + 2, offset + form->length))
            if (byteAt(index) < 0x80 || byteAt(index) > 0xBF)
                return 0;
        return form->length;
    }

    /// The offset of the first byte of @p source that is not UTF-8.
    [[nodiscard]] std::optional<std::size_t> firstInvalidUtf8(std::string_view source) noexcept
    {
        auto offset = std::size_t { 0 };
        while (offset < source.size())
        {
            auto const length = utf8SequenceLength(source, offset);
            if (length == 0)
                return offset;
            offset += length;
        }
        return std::nullopt;
    }

} // namespace

WitResult<Lexer> Lexer::create(std::string_view file, std::string_view source, WitLimits const& limits)
{
    auto lexer = Lexer { std::string { file }, source, limits.maxIdentifierBytes };
    if (source.size() > limits.maxSourceBytes)
        return std::unexpected { WitError { .code = WitErrorCode::SourceTooLarge,
                                            .file = std::string { file },
                                            .position = {},
                                            .subject = std::to_string(source.size()) + " bytes" } };
    if (auto const invalid = firstInvalidUtf8(source))
        return std::unexpected { lexer.errorAt(WitErrorCode::InvalidUtf8, *invalid) };
    return lexer;
}

text::SourcePosition Lexer::positionOf(std::size_t offset)
{
    auto const end = std::min(offset, _source.size());
    if (end < _lastPosition.offset)
        _lastPosition = text::SourcePosition {};
    auto position = _lastPosition;
    auto previous = position.offset == 0 ? '\0' : _source[position.offset - 1];
    for (auto const character: _source.substr(position.offset, end - position.offset))
    {
        if (character == '\n' && previous == '\r')
            position.column = 1; // The LF of a CR LF, whose CR already ended the line.
        else if (character == '\n' || character == '\r')
        {
            ++position.line;
            position.column = 1;
        }
        else
            ++position.column;
        previous = character;
    }
    position.offset = end;
    _lastPosition = position;
    return position;
}

WitError Lexer::errorAt(WitErrorCode code, std::size_t offset, std::string subject)
{
    return WitError {
        .code = code, .file = _file, .position = positionOf(offset), .subject = std::move(subject)
    };
}

Token Lexer::tokenFrom(TokenKind kind, std::size_t start, std::size_t textStart)
{
    return Token { .kind = kind,
                   .text = _source.substr(textStart, _offset - textStart),
                   .position = positionOf(start) };
}

WitResult<void> Lexer::skipTrivia()
{
    while (_offset < _source.size())
    {
        auto const rest = _source.substr(_offset);
        if (classOf(rest.front()) == CharacterClass::Space)
        {
            ++_offset;
            continue;
        }
        // A `///` line or a `/**` block (but not the empty block `/**/`) is a doc comment, a token.
        if (rest.starts_with("///") && !rest.starts_with("////"))
            return {};
        if (rest.starts_with("/**") && !rest.starts_with("/**/"))
            return {};
        if (rest.starts_with("//"))
        {
            auto const end = rest.find('\n');
            _offset = end == std::string_view::npos ? _source.size() : _offset + end;
            continue;
        }
        if (!rest.starts_with("/*"))
            return {};
        if (auto skipped = skipBlockComment(); !skipped)
            return skipped;
    }
    return {};
}

WitResult<void> Lexer::skipBlockComment()
{
    auto const start = _offset;
    auto depth = std::size_t { 0 };
    while (_offset < _source.size())
    {
        auto const here = _source.substr(_offset);
        if (here.starts_with("/*"))
        {
            ++depth;
            _offset += 2;
        }
        else if (here.starts_with("*/"))
        {
            _offset += 2;
            if (--depth == 0)
                return {};
        }
        else
            ++_offset;
    }
    return std::unexpected { errorAt(WitErrorCode::UnterminatedComment, start) };
}

WitResult<Token> Lexer::readLabel(std::size_t start, TokenKind kind)
{
    auto const textStart = _offset;
    while (_offset < _source.size() && continuesLabel(_source[_offset]))
        ++_offset;
    auto const label = _source.substr(textStart, _offset - textStart);
    if (label.size() > _maxTokenBytes)
        return std::unexpected { errorAt(
            WitErrorCode::IdentifierTooLong, start, std::to_string(label.size()) + " bytes") };
    if (!isValidLabel(label))
        return std::unexpected { errorAt(WitErrorCode::InvalidIdentifier, start, std::string { label }) };
    if (kind == TokenKind::Identifier && isKeyword(label))
        kind = TokenKind::Keyword;
    return tokenFrom(kind, start, textStart);
}

WitResult<Token> Lexer::readVersion()
{
    auto const start = _offset;
    while (_offset < _source.size() && isVersionCharacter(_source[_offset]))
        ++_offset;
    // A SemVer never ends in `.`: one there is the `.` of `use a:b/c@1.0.0.{x}`, which follows it.
    while (_offset > start && _source[_offset - 1] == '.')
        --_offset;
    if (_offset == start)
        return std::unexpected { errorAt(WitErrorCode::InvalidVersion, start) };
    if (_offset - start > _maxTokenBytes)
        return std::unexpected { errorAt(
            WitErrorCode::IdentifierTooLong, start, std::to_string(_offset - start) + " bytes") };
    return tokenFrom(TokenKind::Version, start, start);
}

WitResult<Token> Lexer::next(LexMode mode)
{
    if (auto skipped = skipTrivia(); !skipped)
        return std::unexpected { std::move(skipped.error()) };
    auto const start = _offset;
    if (_offset >= _source.size())
        return Token { .kind = TokenKind::End, .text = {}, .position = positionOf(start) };
    if (mode == LexMode::Version)
        return readVersion();

    auto const rest = _source.substr(_offset);
    switch (classOf(rest.front()))
    {
        case CharacterClass::Lower:
        case CharacterClass::Upper: return readLabel(start, TokenKind::Identifier);
        case CharacterClass::Percent:
            ++_offset;
            if (_offset >= _source.size() || !continuesLabel(_source[_offset]))
                return std::unexpected { errorAt(WitErrorCode::InvalidIdentifier, start, "%") };
            return readLabel(start, TokenKind::ExplicitIdentifier);
        case CharacterClass::Digit: {
            while (_offset < _source.size() && classOf(_source[_offset]) == CharacterClass::Digit)
                ++_offset;
            if (_offset - start > _maxTokenBytes)
                return std::unexpected { errorAt(
                    WitErrorCode::IdentifierTooLong, start, std::to_string(_offset - start) + " bytes") };
            return tokenFrom(TokenKind::Integer, start, start);
        }
        case CharacterClass::Slash:
            if (rest.starts_with("///"))
            {
                auto const end = rest.find('\n');
                _offset = end == std::string_view::npos ? _source.size() : _offset + end;
                auto token = tokenFrom(TokenKind::DocComment, start, start + 3);
                if (token.text.ends_with('\r'))
                    token.text.remove_suffix(1);
                return token;
            }
            if (rest.starts_with("/**"))
            {
                // skipTrivia() left a doc block here: skip it as the block comment it also is, and keep its
                // text.
                if (auto skipped = skipBlockComment(); !skipped)
                    return std::unexpected { std::move(skipped.error()) };
                return Token { .kind = TokenKind::DocComment,
                               .text = _source.substr(start + 3, _offset - 2 - (start + 3)),
                               .position = positionOf(start) };
            }
            ++_offset;
            return tokenFrom(TokenKind::Punctuation, start, start);
        case CharacterClass::Minus:
            if (rest.starts_with("->"))
            {
                _offset += 2;
                return tokenFrom(TokenKind::Punctuation, start, start);
            }
            // A `-` starts no token: it is a label missing its first word.
            while (_offset < _source.size() && continuesLabel(_source[_offset]))
                ++_offset;
            return std::unexpected { errorAt(
                WitErrorCode::InvalidIdentifier,
                start,
                std::string { _source.substr(start, std::min(_offset - start, _maxTokenBytes)) }) };
        case CharacterClass::Punctuation: ++_offset; return tokenFrom(TokenKind::Punctuation, start, start);
        case CharacterClass::Space:
        case CharacterClass::Other: break;
    }
    return std::unexpected { errorAt(WitErrorCode::InvalidCharacter, start) };
}

} // namespace isoline::wit
