// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace isoline::json
{

/// Why reading a JSON text failed.
///
/// The enumerators are the rows of ReadErrorTable, in the same order; adding an error is adding an enumerator
/// here and a row there.
enum class ReadErrorCode : uint8_t
{
    UnexpectedEnd,
    UnexpectedCharacter,
    TrailingText,
    InvalidNumber,
    NumberTooLarge,
    InvalidEscape,
    LoneSurrogate,
    InvalidUtf8,
    ControlCharacter,
    DuplicateName,
    TooDeep,
    TooManyValues,
    TooLarge,
};

/// The last ReadErrorCode enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastReadErrorCode = ReadErrorCode::TooLarge;

/// One row of ReadErrorTable: an error and what to tell a person about it.
struct ReadErrorRow
{
    ReadErrorCode code;       ///< The error this row describes; equal to the row's index.
    std::string_view message; ///< What is wrong, without the place.
};

/// Every read error, one row per ReadErrorCode enumerator, in enumerator order.
inline constexpr auto ReadErrorTable = std::to_array<ReadErrorRow>({
    { .code = ReadErrorCode::UnexpectedEnd, .message = "the text ends too early" },
    { .code = ReadErrorCode::UnexpectedCharacter, .message = "unexpected character" },
    { .code = ReadErrorCode::TrailingText, .message = "text after the value" },
    { .code = ReadErrorCode::InvalidNumber, .message = "malformed number" },
    { .code = ReadErrorCode::NumberTooLarge, .message = "number too large" },
    { .code = ReadErrorCode::InvalidEscape, .message = "unknown or malformed escape" },
    { .code = ReadErrorCode::LoneSurrogate, .message = "surrogate without its other half" },
    { .code = ReadErrorCode::InvalidUtf8, .message = "malformed UTF-8" },
    { .code = ReadErrorCode::ControlCharacter, .message = "unescaped control character in a string" },
    { .code = ReadErrorCode::DuplicateName, .message = "name used twice in an object" },
    { .code = ReadErrorCode::TooDeep, .message = "nested too deeply" },
    { .code = ReadErrorCode::TooManyValues, .message = "too many values" },
    { .code = ReadErrorCode::TooLarge, .message = "text too large" },
});

// As many rows as enumerators, whose codes only rise: each row is at its enumerator's index. Spelled here,
// not through isoline/meta/EnumRows.hpp: this library uses no other of Isoline's.
static_assert(ReadErrorTable.size() == static_cast<std::size_t>(std::to_underlying(LastReadErrorCode)) + 1
                  && std::ranges::adjacent_find(ReadErrorTable,
                                                std::ranges::greater_equal {},
                                                &ReadErrorRow::code)
                         == ReadErrorTable.end(),
              "ReadErrorTable must hold one row per ReadErrorCode, at the index of its enumerator");

/// A failure to read a JSON text: where, and what went wrong.
struct ReadError
{
    uint32_t line = 1;     ///< The line, counted from 1.
    uint32_t column = 1;   ///< The byte in the line, counted from 1.
    ReadErrorCode code {}; ///< What went wrong.

    /// Compares two failures.
    [[nodiscard]] bool operator==(ReadError const&) const noexcept = default;
};

/// What to tell a person about @p code.
/// @param code The error.
/// @return Its row's message, without a place.
[[nodiscard]] constexpr std::string_view messageOf(ReadErrorCode code) noexcept
{
    return ReadErrorTable[static_cast<std::size_t>(code)].message;
}

/// What to tell a person about @p error, its place included.
/// @param error The failure.
/// @return "line 3, column 14: unexpected character", say.
[[nodiscard]] std::string describe(ReadError const& error);

} // namespace isoline::json
