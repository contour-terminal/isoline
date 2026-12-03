// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <variant>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::runtime
{

/// The first of a reference's two words (encodeWords()): `kind | heap.kind << 8 | heap.typeIndex << 32`.
/// @param reference The reference.
/// @return Its tag word.
[[nodiscard]] constexpr uint64_t referenceTagWord(Ref const& reference) noexcept
{
    return uint64_t { static_cast<uint8_t>(reference.kind) }
           | (uint64_t { static_cast<uint8_t>(reference.heap.kind) } << 8U)
           | (uint64_t { reference.heap.typeIndex } << 32U);
}

/// The reference whose two words (encodeWords()) are @p tag and @p address: referenceTagWord()'s inverse.
/// @param tag Its tag word.
/// @param address Its address word; the low 32 bits are the address.
/// @return The reference, as it was stored: nothing is normalized.
[[nodiscard]] constexpr Ref referenceOfWords(uint64_t tag, uint64_t address) noexcept
{
    return Ref { .kind = static_cast<RefKind>(tag & 0xFFU),
                 .heap = { .kind = static_cast<binary::AbstractHeapType>((tag >> 8U) & 0xFFU),
                           .typeIndex = static_cast<uint32_t>(tag >> 32U) },
                 .address = static_cast<uint32_t>(address) };
}

/// The bit at which a reference's one-word form (referenceWord()) holds its heap's kind.
inline constexpr auto ReferenceWordHeapKindShift = 8U;

/// The bit at which a reference's one-word form (referenceWord()) holds its address.
inline constexpr auto ReferenceWordAddressShift = 32U;

/// A reference's one-word form, P5's Ref word and a GC object's reference field (a RefWord, D3):
/// `kind | heap.kind << 8 | address << 32`. It has no room for the heap's type index, which no reference
/// held in it names (a null is its bottom, a GC object's heap its view's top).
/// @param reference The reference.
/// @return Its word.
[[nodiscard]] constexpr uint64_t referenceWord(Ref const& reference) noexcept
{
    return uint64_t { static_cast<uint8_t>(reference.kind) }
           | (uint64_t { static_cast<uint8_t>(reference.heap.kind) } << ReferenceWordHeapKindShift)
           | (uint64_t { reference.address } << ReferenceWordAddressShift);
}

/// The reference whose one-word form (referenceWord()) is @p word: its inverse, with type index 0.
/// @param word The word.
/// @return The reference.
[[nodiscard]] constexpr Ref referenceOfWord(uint64_t word) noexcept
{
    return Ref { .kind = static_cast<RefKind>(word & 0xFFU),
                 .heap = { .kind = static_cast<binary::AbstractHeapType>((word >> ReferenceWordHeapKindShift)
                                                                         & 0xFFU) },
                 .address = static_cast<uint32_t>(word >> ReferenceWordAddressShift) };
}

/// Encodes @p value as two 64-bit words, an exact bijection on values as every engine stores them:
/// decodeWords() gives such a value back bit for bit, and two values equal by operator== give equal words.
///
/// A 32-bit value is zero-extended into the first word, a 64-bit one stored as its bits, a vector as lane 0
/// then lane 1, and a reference as its tag word `kind | heap.kind << 8 | heap.typeIndex << 32`, then its
/// address. A null naming an abstract heap is written as its hierarchy's bottom (nullReference()), so its tag
/// word is the bottom's with type index 0. Precondition (checked): a null names no concrete type, whose
/// bottom only its composite kind decides: normalizedNull() makes it one where it enters the store. A number
/// leaves the second word 0. Words are written as whole integers, never through the value's bytes, so a
/// reference's padding never enters them and the encoding is the same on every host. It is the encoding every
/// engine shares: the interpreter's slots and the raw cells of globals.
/// @param value The value.
/// @param words The two words it goes into.
void encodeWords(Value const& value, std::span<uint64_t, 2> words) noexcept;

/// The value of @p type that encodeWords() encoded into @p words.
///
/// Precondition (checked): a null's tag word names its hierarchy's bottom with type index 0, and its
/// address word is 0, as encodeWords() writes every null: decoding checks the stored form, it never repairs
/// it.
/// @param type The value's type; a reference's heap comes from the words, not from it.
/// @param words The two words.
/// @return The value.
[[nodiscard]] Value decodeWords(binary::ValueType const& type, std::span<uint64_t const, 2> words) noexcept;

/// Whether @p kind is a number's, whose value is its one first word (numberBits(), assignNumber()).
/// @param kind A value kind.
/// @return Whether it is I32, I64, F32 or F64.
[[nodiscard]] constexpr bool isNumber(binary::ValueKind kind) noexcept
{
    return kind <= binary::ValueKind::F64;
}

/// A number's first word, as encodeWords() writes it: its bits, zero-extended (its second word is 0). Inline,
/// as every call between the host and the guest moves its numbers through it; a plain word, never an
/// optional, which GCC builds in memory field by field and reads back whole, a load no store forwards to.
/// @param value A number (isNumber()).
/// @return The word; 0 for a vector or a reference.
[[nodiscard]] inline uint64_t numberBits(Value const& value) noexcept
{
    // By alternative, not through std::visit, whose result GCC builds in memory (about 50 instructions a
    // value, where these are a few compares).
    if (auto const* number = std::get_if<I32>(&value))
        return number->bits;
    if (auto const* number = std::get_if<I64>(&value))
        return number->bits;
    if (auto const* number = std::get_if<F32>(&value))
        return number->bits;
    auto const* number = std::get_if<F64>(&value);
    return number != nullptr ? number->bits : 0;
}

/// Makes @p value the number of kind @p kind whose first word encodeWords() wrote as @p word, in place: a
/// value built apart and copied in would be written field by field and read back whole (GCC), a load no
/// store forwards to.
/// @param value Receives the number.
/// @param kind Its value kind, a number's (isNumber()).
/// @param word Its first word.
inline void assignNumber(Value& value, binary::ValueKind kind, uint64_t word) noexcept
{
    // The number kinds alone (the precondition): a switch names V128 and Ref too, which no caller passes.
    if (kind == binary::ValueKind::I32)
        value.emplace<I32>(I32 { static_cast<uint32_t>(word) });
    else if (kind == binary::ValueKind::I64)
        value.emplace<I64>(I64 { word });
    else if (kind == binary::ValueKind::F32)
        value.emplace<F32>(F32 { static_cast<uint32_t>(word) });
    else
        value.emplace<F64>(F64 { word });
}

/// numberBits() of any value.
/// @param value Any value.
/// @return The word; none for a vector or a reference, whose encoding takes both words.
[[nodiscard]] inline std::optional<uint64_t> numberWord(Value const& value) noexcept
{
    if (!isNumber(kindOf(value)))
        return std::nullopt;
    return numberBits(value);
}

/// The number of kind @p kind whose first word encodeWords() wrote as @p word (assignNumber()).
/// @param kind Its value kind.
/// @param word Its first word.
/// @return The number; none for V128 and Ref, which decodeWords() reads from both words.
[[nodiscard]] inline std::optional<Value> numberOf(binary::ValueKind kind, uint64_t word) noexcept
{
    if (!isNumber(kind))
        return std::nullopt;
    auto value = Value {};
    assignNumber(value, kind, word);
    return value;
}

} // namespace isoline::runtime
