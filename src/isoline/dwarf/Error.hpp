// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/dwarf/Sections.hpp>

namespace isoline::dwarf
{

/// Why debug information could not be read.
///
/// The enumerators are the rows of ErrorTable, in the same order; adding an error is adding an enumerator
/// here and a row there.
enum class ErrorCode : uint8_t
{
    Truncated,
    BadOffset,
    BadForm,
    BadAbbreviation,
    UnsupportedVersion,
    UnsupportedForm,
    UnsupportedUnit,
    TooDeep,
    LimitReached,
    NoSection,
};

/// The last ErrorCode enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastErrorCode = ErrorCode::NoSection;

/// One row of ErrorTable: an error and what to tell a person about it.
struct ErrorRow
{
    ErrorCode code;           ///< The error this row describes; equal to the row's index.
    std::string_view message; ///< What is wrong, without the place.
};

/// Every error, one row per ErrorCode enumerator, in enumerator order.
inline constexpr auto ErrorTable = std::to_array<ErrorRow>({
    { .code = ErrorCode::Truncated, .message = "the data ends too early" },
    { .code = ErrorCode::BadOffset, .message = "an offset or index leads nowhere" },
    { .code = ErrorCode::BadForm, .message = "malformed value, or a value of another kind" },
    { .code = ErrorCode::BadAbbreviation, .message = "malformed or missing abbreviation" },
    { .code = ErrorCode::UnsupportedVersion, .message = "unsupported version of DWARF" },
    { .code = ErrorCode::UnsupportedForm, .message = "unsupported form of an attribute" },
    { .code = ErrorCode::UnsupportedUnit, .message = "unsupported kind of unit" },
    { .code = ErrorCode::TooDeep, .message = "entries nested too deeply" },
    { .code = ErrorCode::LimitReached, .message = "a limit of the reader is reached" },
    { .code = ErrorCode::NoSection, .message = "the section is missing" },
});

// As many rows as enumerators, whose codes only rise: each row is at its enumerator's index.
static_assert(ErrorTable.size() == static_cast<std::size_t>(std::to_underlying(LastErrorCode)) + 1
                  && std::ranges::adjacent_find(ErrorTable, std::ranges::greater_equal {}, &ErrorRow::code)
                         == ErrorTable.end(),
              "ErrorTable must hold one row per ErrorCode, at the index of its enumerator");

/// What to tell a person about @p code.
/// @param code The error.
/// @return Its row's message, without a place.
[[nodiscard]] constexpr std::string_view messageOf(ErrorCode code) noexcept
{
    return ErrorTable[static_cast<std::size_t>(code)].message;
}

/// A failure to read debug information: what went wrong, and where.
struct Error
{
    ErrorCode code {};    ///< What went wrong.
    SectionId section {}; ///< The section being read.
    uint64_t offset = 0;  ///< The place in it: where what could not be read begins.

    /// Compares two failures.
    [[nodiscard]] bool operator==(Error const&) const noexcept = default;
};

/// A value, or why there is none.
template <typename T>
using Expected = std::expected<T, Error>;

/// Describes a failure for a person.
/// @param error The failure.
/// @return Its message with its place, such as "the data ends too early (.debug_info+0x1f)".
[[nodiscard]] std::string describe(Error const& error);

} // namespace isoline::dwarf
