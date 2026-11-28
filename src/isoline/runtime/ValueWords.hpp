// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <type_traits>
#include <variant>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::runtime
{

/// Encodes @p value as two 64-bit words, an exact bijection: decodeWords() gives it back bit for bit, a
/// typed null's heap included, and two values equal by operator== give equal words.
///
/// A 32-bit value is zero-extended into the first word, a 64-bit one stored as its bits, a vector as
/// lane 0 then lane 1, and a reference as its tag word `kind | heap.kind << 8 | heap.typeIndex << 32`,
/// then its address. A number leaves the second word 0. Words are written as whole integers, never
/// through the value's bytes, so a reference's padding never enters them and the encoding is the same on
/// every host. It is the encoding every engine shares: the interpreter's slots and the raw cells of
/// globals.
/// @param value The value.
/// @param words The two words it goes into.
void encodeWords(Value const& value, std::span<uint64_t, 2> words) noexcept;

/// The value of @p type that encodeWords() encoded into @p words.
/// @param type The value's type; a reference's heap comes from the words, not from it.
/// @param words The two words.
/// @return The value.
[[nodiscard]] Value decodeWords(binary::ValueType const& type, std::span<uint64_t const, 2> words) noexcept;

/// A number's first word, as encodeWords() writes it: its bits, zero-extended (its second word is 0). Inline,
/// as every call between the host and the guest moves its numbers through it.
/// @param value Any value.
/// @return The word; none for a vector or a reference, whose encoding takes both words.
[[nodiscard]] inline std::optional<uint64_t> numberWord(Value const& value) noexcept
{
    return std::visit(
        []<typename T>(T const& alternative) -> std::optional<uint64_t> {
            if constexpr (std::is_same_v<T, V128> || std::is_same_v<T, Ref>)
                return std::nullopt;
            else
                return uint64_t { alternative.bits };
        },
        value);
}

/// The number of kind @p kind whose first word encodeWords() wrote as @p word (numberWord()). Inline, as
/// numberWord() is.
/// @param kind Its value kind.
/// @param word Its first word.
/// @return The number; none for V128 and Ref, which decodeWords() reads from both words.
[[nodiscard]] inline std::optional<Value> numberOf(binary::ValueKind kind, uint64_t word) noexcept
{
    switch (kind)
    {
        case binary::ValueKind::I32: return I32 { static_cast<uint32_t>(word) };
        case binary::ValueKind::I64: return I64 { word };
        case binary::ValueKind::F32: return F32 { static_cast<uint32_t>(word) };
        case binary::ValueKind::F64: return F64 { word };
        case binary::ValueKind::V128:
        case binary::ValueKind::Ref: break;
    }
    return std::nullopt;
}

} // namespace isoline::runtime
