// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include <isoline/meta/EnumRows.hpp>
#include <isoline/text/TextError.hpp>

namespace isoline::wit
{

/// Why reading, resolving or generating from WIT failed.
///
/// The enumerators are the rows of WitErrorTable, in the same order; adding an error is adding an
/// enumerator here and a row there.
enum class WitErrorCode : uint8_t
{
    SourceTooLarge,
    InvalidUtf8,
    UnterminatedComment,
    InvalidCharacter,
    InvalidIdentifier,
    IdentifierTooLong,
    UnexpectedToken,
    NestingTooDeep,
    TooManyItems,
    InvalidVersion,
    InvalidGate,
    UnknownName,
    DuplicateName,
    InvalidRename,
    Cycle,
    TypeMismatch,
    InvalidType,
    UnsupportedFeature,
    NameCollision,
    TooManyFiles,
    TooManyPackages,
    TooManyWorldEntries,
    Unreadable,
};

/// The last WitErrorCode enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastWitErrorCode = WitErrorCode::Unreadable;

/// One row of WitErrorTable: an error and the message it is reported with.
struct WitErrorRow
{
    WitErrorCode code;        ///< The error this row describes; equal to the row's index.
    std::string_view message; ///< What a reader is told, before the error's subject.
};

/// Every WIT error, one row per WitErrorCode enumerator, in enumerator order.
inline constexpr auto WitErrorTable = std::to_array<WitErrorRow>({
    { .code = WitErrorCode::SourceTooLarge, .message = "source too large" },
    { .code = WitErrorCode::InvalidUtf8, .message = "invalid UTF-8" },
    { .code = WitErrorCode::UnterminatedComment, .message = "unterminated block comment" },
    { .code = WitErrorCode::InvalidCharacter, .message = "invalid character" },
    { .code = WitErrorCode::InvalidIdentifier, .message = "invalid identifier" },
    { .code = WitErrorCode::IdentifierTooLong, .message = "identifier too long" },
    { .code = WitErrorCode::UnexpectedToken, .message = "unexpected token" },
    { .code = WitErrorCode::NestingTooDeep, .message = "type nesting too deep" },
    { .code = WitErrorCode::TooManyItems, .message = "too many items" },
    { .code = WitErrorCode::InvalidVersion, .message = "invalid version" },
    { .code = WitErrorCode::InvalidGate, .message = "invalid feature gate" },
    { .code = WitErrorCode::UnknownName, .message = "unknown name" },
    { .code = WitErrorCode::DuplicateName, .message = "duplicate name" },
    { .code = WitErrorCode::InvalidRename, .message = "invalid rename" },
    { .code = WitErrorCode::Cycle, .message = "cycle" },
    { .code = WitErrorCode::TypeMismatch, .message = "type mismatch" },
    { .code = WitErrorCode::InvalidType, .message = "invalid type" },
    { .code = WitErrorCode::UnsupportedFeature, .message = "unsupported feature" },
    { .code = WitErrorCode::NameCollision, .message = "names collide in C++" },
    { .code = WitErrorCode::TooManyFiles, .message = "too many files" },
    { .code = WitErrorCode::TooManyPackages, .message = "too many packages" },
    { .code = WitErrorCode::TooManyWorldEntries, .message = "too many world entries" },
    { .code = WitErrorCode::Unreadable, .message = "cannot read" },
});

static_assert(meta::firstMisplacedRow<LastWitErrorCode>(WitErrorTable, &WitErrorRow::code)
                  == meta::NoMisplacedRow,
              "WitErrorTable must hold one row per WitErrorCode, at the index of its enumerator");

/// A failure to read WIT: what went wrong, in which file, where, and what it names.
struct WitError
{
    WitErrorCode code;             ///< What went wrong.
    std::string file;              ///< The file it is in, as the reader was given it; empty for none.
    text::SourcePosition position; ///< Where in that file.
    std::string subject;           ///< What it names (a token, a name); empty when it names nothing.
};

/// What reading WIT returns: a value, or the error that stopped it.
template <typename T>
using WitResult = std::expected<T, WitError>;

/// The message of an error's row.
/// @param code The error.
/// @return Its row's message in WitErrorTable.
[[nodiscard]] constexpr std::string_view messageOf(WitErrorCode code) noexcept
{
    return WitErrorTable[static_cast<std::size_t>(code)].message;
}

/// An error as one line: `file:line:column: message: subject`, the parts it lacks left out.
/// @param error The error to describe.
/// @return The line, without a line break.
[[nodiscard]] std::string describe(WitError const& error);

} // namespace isoline::wit
