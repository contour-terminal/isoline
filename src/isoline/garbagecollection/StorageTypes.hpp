// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Types.hpp>

namespace isoline::garbagecollection
{

/// What a struct field or an array element is stored as in the GC heap (D3): one StorageTypeTable row each.
enum class StorageKind : uint8_t
{
    I8,   ///< The packed type i8.
    I16,  ///< The packed type i16.
    I32,  ///< An i32.
    I64,  ///< An i64.
    F32,  ///< An f32.
    F64,  ///< An f64.
    V128, ///< A v128.
    Ref,  ///< A reference of any heap type: a RefWord.
};

/// The last StorageKind enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastStorageKind = StorageKind::Ref;

/// One row of StorageTypeTable: a storage kind, the storage type it stores, and its place in an object.
struct StorageTypeRow
{
    StorageKind kind;          ///< The storage kind; equal to the row's index.
    binary::PackedType packed; ///< Its packed type: None for a value type.
    binary::ValueKind value;   ///< The value kind it stores; I32 for a packed type (unpackedType()).
    uint32_t bytes;            ///< Its size in bytes.
    uint32_t alignment;        ///< Its alignment in an object: natural, capped at ObjectAlignment (D3).
};

/// Every storage kind, one row each, in StorageKind order. A reference is a RefWord, 8 bytes (P5's Ref word);
/// a v128 is 16 bytes aligned to 8, not 16 (D3), so that every object is 8-aligned and a subtype's layout is
/// its supertype's with fields appended.
inline constexpr auto StorageTypeTable = std::to_array<StorageTypeRow>({
    { .kind = StorageKind::I8,
      .packed = binary::PackedType::I8,
      .value = binary::ValueKind::I32,
      .bytes = 1,
      .alignment = 1 },
    { .kind = StorageKind::I16,
      .packed = binary::PackedType::I16,
      .value = binary::ValueKind::I32,
      .bytes = 2,
      .alignment = 2 },
    { .kind = StorageKind::I32,
      .packed = binary::PackedType::None,
      .value = binary::ValueKind::I32,
      .bytes = 4,
      .alignment = 4 },
    { .kind = StorageKind::I64,
      .packed = binary::PackedType::None,
      .value = binary::ValueKind::I64,
      .bytes = 8,
      .alignment = 8 },
    { .kind = StorageKind::F32,
      .packed = binary::PackedType::None,
      .value = binary::ValueKind::F32,
      .bytes = 4,
      .alignment = 4 },
    { .kind = StorageKind::F64,
      .packed = binary::PackedType::None,
      .value = binary::ValueKind::F64,
      .bytes = 8,
      .alignment = 8 },
    { .kind = StorageKind::V128,
      .packed = binary::PackedType::None,
      .value = binary::ValueKind::V128,
      .bytes = 16,
      .alignment = 8 },
    { .kind = StorageKind::Ref,
      .packed = binary::PackedType::None,
      .value = binary::ValueKind::Ref,
      .bytes = 8,
      .alignment = 8 },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: StorageTypeTable)
            if (std::to_underlying(row.kind) != index++)
                return false;
        return index == std::to_underlying(LastStorageKind) + std::size_t { 1 };
    }(),
    "StorageTypeTable must hold one row per StorageKind, at the index of its enumerator");

/// The alignment of every object, and the granule its size rounds to (D3).
inline constexpr uint32_t ObjectAlignment = 8;

static_assert(std::ranges::all_of(StorageTypeTable,
                                  [](StorageTypeRow const& row) {
                                      return row.alignment <= ObjectAlignment
                                             && row.bytes % row.alignment == 0;
                                  }),
              "a storage kind is aligned to at most an object's alignment, and its size is a multiple of it");

/// The row of @p kind.
/// @param kind The storage kind.
/// @return Its StorageTypeTable row.
[[nodiscard]] constexpr StorageTypeRow const& storageRowOf(StorageKind kind) noexcept
{
    return StorageTypeTable[std::to_underlying(kind)];
}

/// The storage kind a field or an element of @p storage is stored as: the row of its packed type, or of its
/// value type's kind.
/// @param storage The storage type, as a struct or an array type declares it.
/// @return Its storage kind.
[[nodiscard]] constexpr StorageKind storageKindOf(binary::StorageType const& storage) noexcept
{
    auto const value = binary::unpackedType(storage).kind;
    auto const row = std::ranges::find_if(StorageTypeTable, [&](StorageTypeRow const& candidate) {
        return candidate.packed == storage.packed && candidate.value == value;
    });
    // Every PackedType and every ValueKind has a row, so the lookup always finds one.
    Require(row != StorageTypeTable.end());
    return row->kind;
}

/// A packed field's or element's stored bits read back as an i32 (struct.get_s/_u, array.get_s/_u).
///
/// Precondition (checked): @p kind is packed.
/// @param kind The packed storage kind, i8 or i16.
/// @param bits The stored bits, in the low bits; the bits above the kind's width are ignored.
/// @param extension Sign- or zero-extends them.
/// @return The i32, as its bits.
[[nodiscard]] constexpr uint32_t unpack(StorageKind kind, uint32_t bits, binary::Extension extension) noexcept
{
    auto const& row = storageRowOf(kind);
    Require(row.packed != binary::PackedType::None);
    auto const width = row.bytes * 8;
    auto const value = bits & ((uint32_t { 1 } << width) - 1);
    auto const signBit = uint32_t { 1 } << (width - 1);
    if (extension == binary::Extension::Sign && (value & signBit) != 0)
        return value | ~((uint32_t { 1 } << width) - 1);
    return value;
}

} // namespace isoline::garbagecollection
