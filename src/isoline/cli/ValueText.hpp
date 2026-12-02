// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <string>
#include <string_view>

#include <isoline/api/Types.hpp>
#include <isoline/text/TextLimits.hpp>

// The values `run` reads from its command line and prints: an export's arguments and its results.
namespace isoline::cli
{

/// Reads one argument of an invoked export, as the text format writes a constant of @p type (spec §6.3):
/// an integer in decimal or `0x` hexadecimal, `_` between digits, signed or unsigned within the type's
/// range (`-1` and `4294967295` are one i32); a float in decimal or hexadecimal, `inf`, `nan` or
/// `nan:0x…`, each signed or not.
/// @param text The argument.
/// @param type The parameter's type.
/// @param limits The limits of text: the longest number (TextLimits::maxNumberLength).
/// @return The value; or why it is none of @p type: it is no number, out of the type's range, too long,
///         or of a `v128` or reference type, which no argument gives.
[[nodiscard]] std::expected<api::Value, std::string> parseArgument(std::string_view text,
                                                                   api::ValueType type,
                                                                   text::TextLimits const& limits);

/// Writes one result of an invoked export: an integer in signed decimal; a float in the shortest decimal
/// that reads back as it, `inf`, `nan` for the canonical NaN and `nan:0x…` for one of another payload,
/// each signed by a `-`; a `v128` as its four i32 lanes, `i32x4 a b c d`; a reference as what it refers
/// to, `ref.null`, `ref.func`, `ref.extern` or `ref.exn`.
/// @param value The result.
/// @return Its text.
[[nodiscard]] std::string formatResult(api::Value const& value);

} // namespace isoline::cli
