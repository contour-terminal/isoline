// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <string_view>

// What the reader and the writer both know of a string's characters.
namespace isoline::json::detail
{

/// A character written as a backslash and a letter.
struct ShortEscape
{
    char letter;    ///< The letter after the backslash.
    char character; ///< The character it stands for.
};

/// The characters a string cannot hold otherwise that have such an escape (RFC 8259, section 7). The slash's
/// is left out: only reading knows it, since a slash needs none.
inline constexpr auto ShortEscapes = std::to_array<ShortEscape>({
    { .letter = '"', .character = '"' },
    { .letter = '\\', .character = '\\' },
    { .letter = 'b', .character = '\b' },
    { .letter = 'f', .character = '\f' },
    { .letter = 'n', .character = '\n' },
    { .letter = 'r', .character = '\r' },
    { .letter = 't', .character = '\t' },
});

/// The first character from @p position on that a string cannot simply hold: a quote, a backslash, a control
/// character, or one outside ASCII, whose encoding is to be checked.
/// @param text The text.
/// @param position Where to start, at most its size.
/// @return Its position; the text's size when there is none.
[[nodiscard]] std::size_t endOfPlainText(std::string_view text, std::size_t position) noexcept;

/// The length of the UTF-8 sequence @p text starts with.
/// @param text The text, whose first byte is not ASCII.
/// @return 2 to 4; 0 when it starts with none: a stray or missing continuation byte, an overlong form, a
///         surrogate, or a code point beyond U+10FFFF.
[[nodiscard]] std::size_t sequenceLength(std::string_view text) noexcept;

} // namespace isoline::json::detail
