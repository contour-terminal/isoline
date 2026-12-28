// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/Characters.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/Wide.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// A character with a short escape.
    struct EscapeRow
    {
        uint32_t character;
        char letter; ///< What stands behind the backslash.
    };

    constexpr auto Escapes = std::to_array<EscapeRow>({
        { .character = 0x00, .letter = '0' },
        { .character = 0x07, .letter = 'a' },
        { .character = 0x08, .letter = 'b' },
        { .character = 0x09, .letter = 't' },
        { .character = 0x0a, .letter = 'n' },
        { .character = 0x0b, .letter = 'v' },
        { .character = 0x0c, .letter = 'f' },
        { .character = 0x0d, .letter = 'r' },
        { .character = 0x22, .letter = '"' },
        { .character = 0x27, .letter = '\'' },
        { .character = 0x5c, .letter = '\\' },
    });

    /// An escape by number: the letter behind the backslash and how many digits follow it.
    struct NumberedEscapeRow
    {
        char letter;
        uint32_t digits;
    };

    constexpr auto NumberedEscapes = std::to_array<NumberedEscapeRow>({
        { .letter = 'x', .digits = 2 },
        { .letter = 'u', .digits = 4 },
        { .letter = 'U', .digits = 8 },
    });

    constexpr auto LastCodePoint = uint32_t { 0x10'ffff };

    [[nodiscard]] constexpr bool isSurrogate(uint32_t character) noexcept
    {
        return character >= 0xd800 && character <= 0xdfff;
    }

    /// Whether a code point can be shown as it is: one that Unicode has, and no control character.
    [[nodiscard]] constexpr bool isShown(uint32_t character) noexcept
    {
        auto const isControl = character < 0x20 || (character >= 0x7f && character < 0xa0);
        return !isControl && !isSurrogate(character) && character <= LastCodePoint;
    }

    void appendUtf8(std::string& text, uint32_t character)
    {
        auto const append = [&text](uint32_t byte) {
            text.push_back(static_cast<char>(byte));
        };
        auto const continued = [&](uint32_t shift) {
            append(0x80U | ((character >> shift) & 0x3fU));
        };
        if (character < 0x80)
            append(character);
        else if (character < 0x800)
        {
            append(0xc0U | (character >> 6U));
            continued(0);
        }
        else if (character < 0x1'0000)
        {
            append(0xe0U | (character >> 12U));
            continued(6);
            continued(0);
        }
        else
        {
            append(0xf0U | (character >> 18U));
            continued(12);
            continued(6);
            continued(0);
        }
    }

    /// Appends a number behind a backslash: a unit of 1, 2 or 4 bytes that is no character to show.
    void appendNumbered(std::string& text, uint32_t character, uint32_t size)
    {
        auto const output = std::back_inserter(text);
        if (size == 1)
            std::format_to(output, "\\x{:02x}", character & 0xffU);
        else if (character <= 0xffff)
            std::format_to(output, "\\u{:04x}", character);
        else
            std::format_to(output, "\\U{:08x}", character);
    }

    /// A character read from the front of a text.
    struct Decoded
    {
        uint32_t character = 0;
        std::size_t units = 1; ///< How many units it takes.
        bool isValid = false;  ///< Whether it is a character: else it is a unit that is part of none.
    };

    [[nodiscard]] uint32_t unitAt(std::span<std::byte const> units, uint32_t size, std::size_t index)
    {
        auto unit = uint32_t { 0 };
        for (auto const byte: std::views::iota(0U, size))
            unit |= std::to_integer<uint32_t>(units[(index * size) + byte]) << (8 * byte);
        return unit;
    }

    [[nodiscard]] Decoded decodeUtf8(std::span<std::byte const> bytes)
    {
        auto const first = std::to_integer<uint32_t>(bytes[0]);
        if (first < 0x80)
            return { .character = first, .units = 1, .isValid = true };
        auto const invalid = Decoded { .character = first };
        // As many as the first byte has bits set at its top.
        auto const length = static_cast<std::size_t>(std::countl_one(static_cast<uint8_t>(first)));
        if (length < 2 || length > 4 || bytes.size() < length)
            return invalid;
        auto character = first & (0x7fU >> length);
        for (auto const byte: bytes.subspan(1, length - 1))
        {
            auto const continued = std::to_integer<uint32_t>(byte);
            if ((continued & 0xc0U) != 0x80)
                return invalid;
            character = (character << 6U) | (continued & 0x3fU);
        }
        // The least of each length: a shorter form of the character would have done.
        constexpr auto Least = std::to_array<uint32_t>({ 0, 0, 0x80, 0x800, 0x1'0000 });
        if (character < Least[length] || isSurrogate(character) || character > LastCodePoint)
            return invalid;
        return { .character = character, .units = length, .isValid = true };
    }

    [[nodiscard]] Decoded decodeUtf16(std::span<std::byte const> units)
    {
        auto const first = unitAt(units, 2, 0);
        if (!isSurrogate(first))
            return { .character = first, .units = 1, .isValid = true };
        if (first < 0xdc00 && units.size() >= 4)
            if (auto const second = unitAt(units, 2, 1); second >= 0xdc00 && second <= 0xdfff)
                return { .character = 0x1'0000 + ((first - 0xd800) << 10U) + (second - 0xdc00),
                         .units = 2,
                         .isValid = true };
        return { .character = first };
    }

    [[nodiscard]] Decoded decode(std::span<std::byte const> units, uint32_t size)
    {
        switch (size)
        {
            case 1: return decodeUtf8(units);
            case 2: return decodeUtf16(units);
            default: return { .character = unitAt(units, 4, 0), .units = 1, .isValid = true };
        }
    }

    /// Appends a character of a string or in quotes of its own.
    void append(std::string& text, Decoded const& decoded, uint32_t size, Quote quote)
    {
        auto const other = quote == Quote::String ? Quote::Character : Quote::String;
        auto const escape = std::ranges::find(Escapes, decoded.character, &EscapeRow::character);
        if (decoded.isValid && escape != Escapes.end()
            && decoded.character != static_cast<uint32_t>(std::to_underlying(other)))
        {
            text.push_back('\\');
            text.push_back(escape->letter);
        }
        else if (decoded.isValid && isShown(decoded.character))
            appendUtf8(text, decoded.character);
        else
            appendNumbered(text, decoded.character, size);
    }

    /// The character an escape stands for.
    /// @param text The text behind the backslash.
    [[nodiscard]] std::optional<uint32_t> parseEscape(std::string_view text)
    {
        if (text.empty())
            return std::nullopt;
        if (text.size() == 1)
        {
            auto const row = std::ranges::find(Escapes, text.front(), &EscapeRow::letter);
            return row != Escapes.end() ? std::optional { row->character } : std::nullopt;
        }
        auto const row = std::ranges::find(NumberedEscapes, text.front(), &NumberedEscapeRow::letter);
        if (row == NumberedEscapes.end() || text.size() - 1 > row->digits)
            return std::nullopt;
        return Wide::parse(text.substr(1), 16).transform([](Wide const& number) {
            return static_cast<uint32_t>(number.low);
        });
    }

} // namespace

void appendCharacter(std::string& text, uint32_t character, uint32_t size, Quote quote)
{
    append(
        text, { .character = character, .units = 1, .isValid = size != 1 || character < 0x80 }, size, quote);
}

std::string characterText(uint32_t character, uint32_t size)
{
    auto text = std::string { "'" };
    appendCharacter(text, character, size, Quote::Character);
    text.push_back('\'');
    return text;
}

StringText stringText(std::span<std::byte const> units, uint32_t size, uint32_t longest)
{
    auto result = StringText {};
    while (units.size() >= size && result.characters < longest)
    {
        auto const decoded = decode(units, size);
        append(result.text, decoded, size, Quote::String);
        units = units.subspan(decoded.units * size);
        ++result.characters;
    }
    return result;
}

std::string inQuotes(QuotedString const& string)
{
    return std::format("\"{}\"{}", string.text, string.extent == TextExtent::Whole ? "" : "...");
}

std::string shownName(std::string_view name)
{
    auto result = std::string {};
    result.reserve(name.size());
    auto bytes = std::as_bytes(std::span { name });
    while (!bytes.empty())
    {
        auto const decoded = decodeUtf8(bytes);
        if (decoded.isValid && isShown(decoded.character))
            appendUtf8(result, decoded.character);
        else if (decoded.units == 1)
            appendNumbered(result, decoded.character, 1);
        else
            // A control character beyond ASCII, whose bytes would not be one character each.
            appendNumbered(result, decoded.character, 4);
        bytes = bytes.subspan(decoded.units);
    }
    return result;
}

std::string validUtf8(std::string_view text)
{
    constexpr auto Replacement = uint32_t { 0xfffd };
    auto result = std::string {};
    result.reserve(text.size());
    auto bytes = std::as_bytes(std::span { text });
    while (!bytes.empty())
    {
        auto const decoded = decodeUtf8(bytes);
        appendUtf8(result, decoded.isValid ? decoded.character : Replacement);
        bytes = bytes.subspan(decoded.units);
    }
    return result;
}

std::optional<uint32_t> parseCharacter(std::string_view text, uint32_t size)
{
    if (text.size() < 3 || text.front() != '\'' || text.back() != '\'')
        return std::nullopt;
    auto const inner = text.substr(1, text.size() - 2);
    if (inner.front() == '\\')
    {
        auto const character = parseEscape(inner.substr(1));
        auto const fits = character.has_value() && (size >= 4 || *character >> (8 * size) == 0);
        return fits ? character : std::nullopt;
    }
    auto const decoded = decodeUtf8(std::as_bytes(std::span { inner }));
    // A character of 1 byte is one of UTF-8, which has only those below 128 in it.
    auto const isTooLarge =
        (size == 1 && decoded.character > 0x7f) || (size == 2 && decoded.character > 0xffff);
    if (!decoded.isValid || decoded.units != inner.size() || inner == "'" || isTooLarge)
        return std::nullopt;
    return decoded.character;
}

} // namespace isoline::symbols::detail
