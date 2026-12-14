// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <type_traits>
#include <variant>

#include <isoline/binary/Types.hpp>
#include <isoline/validate/Subtyping.hpp>

namespace isoline::runtime
{

/// A 32-bit integer, as its bits; whether it is signed is the instruction's to decide.
struct I32
{
    uint32_t bits = 0; ///< The value's bits.

    bool operator==(I32 const&) const = default;
};

/// A 64-bit integer, as its bits.
struct I64
{
    uint64_t bits = 0; ///< The value's bits.

    bool operator==(I64 const&) const = default;
};

/// A 32-bit float, as its IEEE 754 bits: floats are carried as bits always, so a NaN's payload and
/// sign survive every move, as the spec requires of everything that is not arithmetic.
struct F32
{
    uint32_t bits = 0; ///< The value's IEEE 754 bits.

    bool operator==(F32 const&) const = default;
};

/// A 64-bit float, as its IEEE 754 bits.
struct F64
{
    uint64_t bits = 0; ///< The value's IEEE 754 bits.

    bool operator==(F64 const&) const = default;
};

/// A 128-bit vector, as two 64-bit halves, the low half first.
struct V128
{
    std::array<uint64_t, 2> lanes {}; ///< The low and the high 64 bits.

    bool operator==(V128 const&) const = default;
};

/// The vector whose bytes, lowest lane byte first, are @p bytes: as memory and v128.const hold one.
///
/// Composed byte by byte, so the result is the same on hosts of either byte order.
/// @param bytes The 16 bytes, byte 0 the lowest byte of lane 0.
/// @return The vector.
[[nodiscard]] constexpr V128 v128FromBytes(std::span<std::byte const, 16> bytes) noexcept
{
    auto vector = V128 {};
    for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size()))
        vector.lanes[index / 8] |= uint64_t { std::to_integer<uint8_t>(bytes[index]) } << (8U * (index % 8));
    return vector;
}

/// The bytes of @p vector, lowest lane byte first: as memory and v128.const hold it.
///
/// Decomposed byte by byte, so the result is the same on hosts of either byte order.
/// @param vector The vector.
/// @return Its 16 bytes, byte 0 the lowest byte of lane 0.
[[nodiscard]] constexpr std::array<std::byte, 16> v128ToBytes(V128 vector) noexcept
{
    auto bytes = std::array<std::byte, 16> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size()))
        bytes[index] = static_cast<std::byte>(vector.lanes[index / 8] >> (8U * (index % 8)));
    return bytes;
}

/// What a reference refers to.
enum class RefKind : uint8_t
{
    Null,   ///< Nothing: the null reference of its heap.
    Func,   ///< A function instance, by its store address.
    Extern, ///< A host object, by an address the embedder assigns.
    Exn,    ///< An exception instance, by its store address (exception handling's exnref).
};

/// The last RefKind enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastRefKind = RefKind::Exn;

/// A reference value.
///
/// Every engine stores a null as the bottom of its hierarchy (bottomOf()): nofunc, noextern or noexn, with
/// type index 0. A null's static type is erased at run time, so nothing but its hierarchy is kept of it, and
/// a non-null reference's heap depends only on its kind: a reference is the same value whichever path made
/// it.
struct Ref
{
    RefKind kind = RefKind::Null; ///< What it refers to.
    binary::HeapType heap {};     ///< The heap it belongs to; a null's is its hierarchy's bottom.
    uint32_t address = 0;         ///< The referent's address; meaningful unless kind is Null.

    bool operator==(Ref const&) const = default;
};

/// The bottom of @p heap's hierarchy (validate::HeapTable's bottom column): the heap a null of @p heap is
/// stored as.
///
/// A heap no enumerator names, which a host may claim, is given back as it is: checkValues() refuses it.
/// @param heap Any heap.
/// @return NoFunc, NoExtern or NoExn with type index 0; bot for bot, which belongs to no hierarchy; and
///         @p heap itself when no enumerator names its kind.
[[nodiscard]] constexpr binary::HeapType bottomOf(binary::HeapType heap) noexcept
{
    auto const index = static_cast<std::size_t>(heap.kind);
    if (index >= validate::HeapTable.size())
        return heap;
    return binary::HeapType { .kind = validate::HeapTable[index].bottom, .typeIndex = 0 };
}

/// The null reference of @p heap's hierarchy, as every engine stores it: its heap the bottom (bottomOf()).
/// @param heap Any heap of the hierarchy, as a type names it.
/// @return The null reference.
[[nodiscard]] constexpr Ref nullReference(binary::HeapType heap) noexcept
{
    return Ref { .kind = RefKind::Null, .heap = bottomOf(heap), .address = 0 };
}

/// Whether @p reference is in the form every engine stores: not null, or the null of its hierarchy's bottom
/// with type index 0 and address 0 (nullReference()).
/// @param reference Any reference.
/// @return Whether it is stored as it is.
[[nodiscard]] constexpr bool isStoredForm(Ref const& reference) noexcept
{
    return reference.kind != RefKind::Null || reference == nullReference(reference.heap);
}

/// @p reference as every engine stores it: a null as its hierarchy's bottom (nullReference()), anything else
/// as it is. What a reference from a host becomes on entry.
/// @param reference Any reference.
/// @return Its stored form.
[[nodiscard]] constexpr Ref normalizedNull(Ref const& reference) noexcept
{
    if (reference.kind == RefKind::Null)
        return nullReference(reference.heap);
    return reference;
}

/// The bit at which a Ref's word holds its heap's kind: the word is kind | heap.kind << 8 | address << 32.
inline constexpr auto RefWordHeapKindShift = 8U;
/// The bit at which a Ref's word holds its address: the word is kind | heap.kind << 8 | address << 32.
inline constexpr auto RefWordAddressShift = 32U;

/// The one-word form of @p reference that compiled code and table slots hold: kind | heap.kind << 8 |
/// address << 32, the bytes between zero. A heap's type index has no place in it: a stored reference's is
/// always 0, a null's (nullReference()) and a non-null one's alike (storedFormOf()).
/// @param reference A reference in its stored form.
/// @return Its word.
[[nodiscard]] constexpr uint64_t wordOf(Ref const& reference) noexcept
{
    return uint64_t { static_cast<uint8_t>(reference.kind) }
           | (uint64_t { static_cast<uint8_t>(reference.heap.kind) } << RefWordHeapKindShift)
           | (uint64_t { reference.address } << RefWordAddressShift);
}

/// The reference whose word is @p word: wordOf()'s inverse on every stored form.
/// @param word A reference's word.
/// @return The reference, its heap's type index 0.
[[nodiscard]] constexpr Ref refOf(uint64_t word) noexcept
{
    constexpr auto Byte = uint64_t { 0xFF };
    return Ref { .kind = static_cast<RefKind>(word & Byte),
                 .heap = binary::HeapType { .kind = static_cast<binary::AbstractHeapType>(
                                                (word >> RefWordHeapKindShift) & Byte),
                                            .typeIndex = 0 },
                 .address = static_cast<uint32_t>(word >> RefWordAddressShift) };
}

/// A WebAssembly value.
using Value = std::variant<I32, I64, F32, F64, V128, Ref>;

/// The kind of @p value: which value type it belongs to, a reference's heap aside.
/// @param value Any value.
/// @return The ValueKind of its alternative.
[[nodiscard]] constexpr binary::ValueKind kindOf(Value const& value) noexcept
{
    return std::visit(
        []<typename T>(T const&) {
            if constexpr (std::is_same_v<T, I32>)
                return binary::ValueKind::I32;
            else if constexpr (std::is_same_v<T, I64>)
                return binary::ValueKind::I64;
            else if constexpr (std::is_same_v<T, F32>)
                return binary::ValueKind::F32;
            else if constexpr (std::is_same_v<T, F64>)
                return binary::ValueKind::F64;
            else if constexpr (std::is_same_v<T, V128>)
                return binary::ValueKind::V128;
            else
            {
                static_assert(std::is_same_v<T, Ref>, "every Value alternative has a ValueKind");
                return binary::ValueKind::Ref;
            }
        },
        value);
}

/// Whether @p values are one value of each kind @p types names, in order: what the host boundary
/// checks first of arguments, results and exception payloads (a reference's heap is checkValues()'s).
/// @param values The values.
/// @param types The types they must be of.
/// @return Whether the counts match and each value's kind is its type's.
[[nodiscard]] inline bool haveKinds(std::span<Value const> values,
                                    std::span<binary::ValueType const> types) noexcept
{
    return std::ranges::equal(values, types, {}, kindOf, &binary::ValueType::kind);
}

/// The value a local or a table slot of @p type starts with: zero, or the null reference of its hierarchy
/// (nullReference()).
/// @param type The value's type.
/// @return Its default value.
[[nodiscard]] constexpr Value defaultValue(binary::ValueType const& type) noexcept
{
    switch (type.kind)
    {
        case binary::ValueKind::I32: return I32 {};
        case binary::ValueKind::I64: return I64 {};
        case binary::ValueKind::F32: return F32 {};
        case binary::ValueKind::F64: return F64 {};
        case binary::ValueKind::V128: return V128 {};
        case binary::ValueKind::Ref: break;
    }
    return nullReference(type.heap);
}

/// Whether @p value is in the form every engine stores: a number or a vector, or a reference isStoredForm()
/// accepts.
/// @param value Any value.
/// @return Whether it is stored as it is.
[[nodiscard]] constexpr bool isStoredForm(Value const& value) noexcept
{
    auto const* const reference = std::get_if<Ref>(&value);
    return reference == nullptr || isStoredForm(*reference);
}

/// Makes every null reference of @p values its hierarchy's bottom (normalizedNull()), in place: what values
/// from a host become on entry, once checkValues() accepted them.
/// @param values Any values.
constexpr void normalizeNulls(std::span<Value> values) noexcept
{
    for (auto& value: values)
        if (auto* const reference = std::get_if<Ref>(&value))
            *reference = normalizedNull(*reference);
}

} // namespace isoline::runtime
