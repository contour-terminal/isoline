// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <ranges>
#include <span>
#include <variant>

#include <isoline/binary/Types.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/StorageTypes.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::runtime
{

/// The value of the field or element at @p at, stored as @p kind (D3, host byte order): a packed one
/// extended to an i32 as @p extension says (struct.get_s, struct.get_u), a reference read from its one word.
/// What every reader of an object's fields shares: the reference interpreter and the host's accessors.
/// @param at The field's or element's first byte.
/// @param kind How it is stored.
/// @param extension How a packed one extends: Sign, or anything else for zero.
/// @return Its value; a reference without a type index, as a non-null object needs none (D2).
[[nodiscard]] inline Value readStored(std::byte const* at,
                                      garbagecollection::StorageKind kind,
                                      binary::Extension extension) noexcept
{
    using garbagecollection::StorageKind;
    auto const load = [at]<typename T>(T bits) noexcept {
        std::memcpy(&bits, at, sizeof(bits));
        return bits;
    };
    switch (kind)
    {
        case StorageKind::I8: {
            auto const bits = load(uint8_t {});
            return I32 { extension == binary::Extension::Sign
                             ? static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(bits)))
                             : uint32_t { bits } };
        } // uncovered(case-return-brace)
        case StorageKind::I16: {
            auto const bits = load(uint16_t {});
            return I32 { extension == binary::Extension::Sign
                             ? static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(bits)))
                             : uint32_t { bits } };
        } // uncovered(case-return-brace)
        case StorageKind::I32: return I32 { load(uint32_t {}) };
        case StorageKind::I64: return I64 { load(uint64_t {}) };
        case StorageKind::F32: return F32 { load(uint32_t {}) };
        case StorageKind::F64: return F64 { load(uint64_t {}) };
        case StorageKind::V128: return V128 { .lanes = load(std::array<uint64_t, 2> {}) };
        case StorageKind::Ref: break;
    }
    return refOf(load(uint64_t {}));
}

/// Writes @p value into the field or element at @p at, stored as @p kind (D3, host byte order): a packed kind
/// keeps the i32's low bits, a reference its one word. Precondition: @p value is of @p kind's value kind.
/// @param at The field's or element's first byte.
/// @param kind How it is stored.
/// @param value Its new value.
inline void writeStored(std::byte* at, garbagecollection::StorageKind kind, Value const& value) noexcept
{
    using garbagecollection::StorageKind;
    auto const save = [at](auto const bits) noexcept {
        std::memcpy(at, &bits, sizeof(bits));
    };
    switch (kind)
    {
        case StorageKind::I8: save(static_cast<uint8_t>(std::get<I32>(value).bits)); return;
        case StorageKind::I16: save(static_cast<uint16_t>(std::get<I32>(value).bits)); return;
        case StorageKind::I32: save(std::get<I32>(value).bits); return;
        case StorageKind::I64: save(std::get<I64>(value).bits); return;
        case StorageKind::F32: save(std::get<F32>(value).bits); return;
        case StorageKind::F64: save(std::get<F64>(value).bits); return;
        case StorageKind::V128: save(std::get<V128>(value).lanes); return;
        case StorageKind::Ref: break;
    }
    save(wordOf(std::get<Ref>(value)));
}

/// Whether elements stored as @p kind are copied to and from the host as plain little-endian bytes: every
/// number and packed type. A reference is no bytes a host may see or make, and a v128 is two words, whose
/// lanes convertLittleEndian() does not know.
/// @param kind How the elements are stored.
/// @return Whether they are.
[[nodiscard]] constexpr bool copiesAsBytes(garbagecollection::StorageKind kind) noexcept
{
    auto const value = garbagecollection::storageRowOf(kind).value;
    return value != binary::ValueKind::Ref && value != binary::ValueKind::V128;
}

/// The length of an array of @p byteCount bytes of elements, if its header and elements are within
/// @p maxHeapBytes, at most garbagecollection::MaxHeapBytes, so that it fits its u32. The heap holds only half
/// of its limit live, so an array with a length may still be refused by the allocation.
/// @param byteCount The elements' size, a whole number of elements.
/// @param elementBytes One element's size.
/// @param maxHeapBytes The heap's limit (StoreLimits::maxGcHeapBytes).
/// @return The length; none for an array past the limit.
[[nodiscard]] constexpr std::optional<uint32_t> arrayLengthOf(uint64_t byteCount,
                                                              uint32_t elementBytes,
                                                              uint64_t maxHeapBytes) noexcept
{
    if (maxHeapBytes < garbagecollection::ArrayHeaderBytes
        || byteCount > maxHeapBytes - garbagecollection::ArrayHeaderBytes)
        return std::nullopt;
    return static_cast<uint32_t>(byteCount / elementBytes);
}

/// Converts @p elements in place between the host's byte order, in which an object holds them, and
/// little-endian, in which linear memory and data segments do. It is its own inverse, and nothing where the
/// host is little-endian. The host's order is a parameter so that tests run both branches on every host.
/// @tparam HostOrder The host's byte order; native unless a test simulates the other.
/// @param elements Whole elements of a kind copiesAsBytes() names.
/// @param elementBytes One element's size.
template <std::endian HostOrder = std::endian::native>
void convertLittleEndian([[maybe_unused]] std::span<std::byte> elements,
                         [[maybe_unused]] uint32_t elementBytes) noexcept
{
    if constexpr (HostOrder == std::endian::big)
        for (auto const index: std::views::iota(std::size_t { 0 }, elements.size() / elementBytes))
            std::ranges::reverse(elements.subspan(index * elementBytes, elementBytes));
}

} // namespace isoline::runtime
