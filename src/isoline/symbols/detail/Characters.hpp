// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::symbols::detail
{

/// What ends a text in quotes, and is escaped in it.
enum class Quote : char
{
    Character = '\'',
    String = '"',
};

/// Writes one character so that a person can read it: as it is, or as one of C's escapes. Whatever the
/// number, the result is valid UTF-8.
/// @param text What to append to.
/// @param character The character: a code point for one of 2 or 4 bytes, else a byte, which is a character by
///                  itself only below 128.
/// @param size The bytes a character of its type has: 1, 2 or 4.
/// @param quote The quotes it stands in.
void appendCharacter(std::string& text, uint32_t character, uint32_t size, Quote quote);

/// A character as text() of a Value shows it, `'A'`.
/// @param character The character, as for appendCharacter().
/// @param size The bytes a character of its type has.
/// @return It in quotes.
[[nodiscard]] std::string characterText(uint32_t character, uint32_t size);

/// What a string's first characters look like.
struct StringText
{
    std::string text {};     ///< The characters, escaped, without quotes.
    uint32_t characters = 0; ///< How many characters it has: code points where they are valid, else units.
};

/// The text of characters of UTF-8, UTF-16 or UTF-32, little endian. A unit that is part of no character is
/// shown as `\xNN` or by its number.
/// @param units The bytes, a multiple of @p size.
/// @param size The bytes of a unit: 1, 2 or 4.
/// @param longest The most characters to show.
/// @return The text; fewer than @p longest characters mean that all units were used.
[[nodiscard]] StringText stringText(std::span<std::byte const> units, uint32_t size, uint32_t longest);

/// A string as text() of a Value shows it.
/// @param string The string, or its beginning.
/// @return It in quotes, with `...` behind one that is cut.
[[nodiscard]] std::string inQuotes(QuotedString const& string);

/// A name of the debug information as it can be shown: valid UTF-8 without control characters. Only a damaged
/// one is changed: what is no character to show becomes an escape.
/// @param name The name, of any bytes.
/// @return It.
[[nodiscard]] std::string shownName(std::string_view name);

/// A text of any bytes as valid UTF-8.
/// @param text The text.
/// @return It, with U+FFFD for each byte that is part of no character.
[[nodiscard]] std::string validUtf8(std::string_view text);

/// Reads a character in quotes, as characterText() and C++ write one.
/// @param text The text, `'A'` or `'\n'`.
/// @param size The bytes a character of its type has: 1, 2 or 4.
/// @return The character; nothing if this is none, or none of that size.
[[nodiscard]] std::optional<uint32_t> parseCharacter(std::string_view text, uint32_t size);

} // namespace isoline::symbols::detail
