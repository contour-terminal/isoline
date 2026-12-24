// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/detail/Wide.hpp>

namespace isoline::symbols::detail
{

/// Whether the values of a kind of type are one number, which scalarText() shows and parseScalar() reads.
/// @param kind The kind.
/// @return true for numbers, characters, `bool`, enumerations and pointers to objects and functions.
[[nodiscard]] bool isScalar(TypeKind kind) noexcept;

/// The text of a number, a character, a `bool`, an enumeration or a pointer.
/// @param types What looks through types.
/// @param type Its type.
/// @param count How many bits it has: Type::bits, or fewer for a bit field.
/// @param value Them, with 0 above.
/// @return `-5`, `65 'A'`, `true`, `1.5`, `Read | Execute`, `null` or `0x1040`; nothing for a number in a
///         form that is not known.
[[nodiscard]] std::optional<std::string> scalarText(Types const& types,
                                                    Type const& type,
                                                    uint32_t count,
                                                    Wide const& value);

/// The number of a floating-point type.
/// @param count How many bits it has.
/// @param value Them, with 0 above.
/// @return It; nothing for one of a form that neither float nor double is.
[[nodiscard]] std::optional<AnyNumber> realNumber(uint32_t count, Wide const& value) noexcept;

/// The language that a DW_AT_language names.
/// @param code Its DW_LANG number.
/// @return It; Unknown for one whose numbers this library does not know.
[[nodiscard]] SourceLanguage languageOf(uint64_t code) noexcept;

/// What a pointer is to its language, by the name that the debug information has for its type.
/// @param name The type's own DW_AT_name: Rust's compiler gives one to every pointer, C's to none.
/// @return RawPointer, Reference or Box; Plain for any other name.
[[nodiscard]] NumberRole pointerRoleOf(std::string_view name) noexcept;

/// Reads what a person wrote for a value: what scalarText() gives for one, or another way to write it.
/// @param types What looks through types.
/// @param type Its type.
/// @param count How many bits it has.
/// @param text The text: a number, decimal or `0x…`; `true` and `false`; `'x'`; enumerators, also with the
///             name of their enumeration, joined by `|`; `null`.
/// @return The bits, with 0 above; OutOfRange if the type has no such value, NotWritable for a type whose
///         values cannot be written as a text.
[[nodiscard]] std::expected<Wide, SymbolError> parseScalar(Types const& types,
                                                           Type const& type,
                                                           uint32_t count,
                                                           std::string_view text);

/// The text of a real number, for one who has no Type: the shortest that reads back as it.
/// @param count How many bits it has: 32, 64 or 128.
/// @param value Them, with 0 above.
/// @return It, `1.5`, `inf` or `nan`; nothing for any other count.
[[nodiscard]] std::optional<std::string> realNumberText(uint32_t count, Wide const& value);

/// Reads a whole number, decimal or `0x…`, for one who has no Type.
/// @param text The text.
/// @param count How many bits the number has.
/// @param signedness Whether the highest of them is a sign.
/// @return The bits, with 0 above; OutOfRange.
[[nodiscard]] std::expected<Wide, SymbolError> parseWholeNumber(std::string_view text,
                                                                uint32_t count,
                                                                Signedness signedness);

/// Reads a real number, for one who has no Type.
/// @param text The text: what realNumberText() gives, or another way to write it.
/// @param count How many bits the number has.
/// @return The bits, with 0 above; OutOfRange, or NotWritable for another count than 32 and 64.
[[nodiscard]] std::expected<Wide, SymbolError> parseRealNumber(std::string_view text, uint32_t count);

} // namespace isoline::symbols::detail
