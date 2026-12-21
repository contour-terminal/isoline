// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/garbagecollection/StorageTypes.hpp>

namespace isoline::garbagecollection
{

/// A GC object's place in the store's GC heap: its byte offset, with 0 naming no object (D2) and bit 31
/// naming the semispace it lies in (D4).
using HeapOffset = uint32_t;

/// The bytes of every object's header: its TypeId (u32) and an auxiliary u32, the collector's forwarding
/// word, 0 otherwise (D3).
inline constexpr uint32_t ObjectHeaderBytes = 8;

/// Where an object's header holds its TypeId (u32), from the object's start (D3).
inline constexpr uint32_t ObjectTypeIdOffset = 0;

/// Where an object's header holds its auxiliary word (u32), from the object's start: the to-space offset of
/// its copy once a collection forwarded it, 0 otherwise (D3).
inline constexpr uint32_t ObjectForwardingOffset = 4;

/// Where an array's header holds its length (u32), from the object's start (D3).
inline constexpr uint32_t ArrayLengthOffset = 8;

/// The bytes of an array's header: an object's header, then its u32 length, padded to ObjectAlignment (D3).
inline constexpr uint32_t ArrayHeaderBytes = 16;

/// The offsets of a struct's fields, in declaration order, each at its storage kind's alignment (D3): what
/// layoutOf() lays a struct out by, and what an engine that needs one field's offset without a whole
/// ObjectLayout (the interpreter's lowering, the compiler's translation) computes it with, so that every
/// engine agrees on every offset.
class FieldOffsets
{
  public:
    /// The offset of the next field, stored as @p kind, and moves past it.
    /// @param kind The field's storage kind.
    /// @return Its offset from the object's start.
    [[nodiscard]] constexpr uint32_t next(StorageKind kind) noexcept
    {
        auto const& row = storageRowOf(kind);
        auto const offset = alignUp(_end, row.alignment);
        _end = offset + row.bytes;
        return offset;
    }

    /// The struct's size so far: the end of its last field, rounded to ObjectAlignment.
    [[nodiscard]] constexpr uint32_t fixedBytes() const noexcept { return alignUp(_end, ObjectAlignment); }

  private:
    /// @p offset rounded up to a multiple of @p alignment, a power of two.
    [[nodiscard]] static constexpr uint32_t alignUp(uint32_t offset, uint32_t alignment) noexcept
    {
        return (offset + (alignment - 1)) & ~(alignment - 1);
    }

    uint32_t _end = ObjectHeaderBytes; ///< The end of the fields so far.
};

/// Where an object of one struct or array type keeps its fields, the same on every engine and host (D3).
///
/// A struct's fields follow its header in declaration order, each at its storage kind's alignment
/// (StorageTypeTable), so a subtype's layout is its supertype's with fields appended. An array's elements
/// follow its header, each elementBytes wide.
struct ObjectLayout
{
    uint32_t headerBytes = 0;              ///< The header: ObjectHeaderBytes, or ArrayHeaderBytes.
    std::vector<uint32_t> fieldOffsets {}; ///< A struct's fields' offsets from the object's start.
    uint32_t fixedBytes = 0;               ///< A struct's size, or an array's bytes before its elements.
    uint32_t elementBytes = 0;             ///< An array's element size; 0 for a struct.
    std::vector<uint32_t> referenceFieldOffsets {}; ///< The offsets of a struct's reference fields, in order.
    StorageKind elementKind = StorageKind::I32;     ///< What an array's elements are stored as.

    /// Whether both describe the same layout.
    [[nodiscard]] bool operator==(ObjectLayout const&) const = default;
};

/// The layouts of a store's object types, by the TypeId an object's header holds: how a collection finds an
/// object's size and its reference fields.
class IObjectLayouts
{
  public:
    virtual ~IObjectLayouts();

    /// The layout of the objects of the type @p typeId names.
    ///
    /// Precondition: @p typeId names a struct or an array type of the store, as every object's header does.
    /// @param typeId The type's TypeId.
    /// @return Its layout, which lives as long as the store.
    [[nodiscard]] virtual ObjectLayout const& layoutOf(uint32_t typeId) const noexcept = 0;
};

/// The layout of an object of @p type (D3: declaration order, natural alignment capped at ObjectAlignment,
/// the size rounded to it).
///
/// Precondition (checked): @p type is a struct or an array type; a function type has no objects.
/// @param type The struct or array type.
/// @return Its layout.
[[nodiscard]] ObjectLayout layoutOf(binary::CompositeType const& type);

/// An array's byte size, from its length and its layout's element size, rounded to ObjectAlignment.
///
/// It is computed in u64 and never wraps: 2^32 - 1 elements of 16 bytes and the header take 2^36 bytes. A
/// struct layout, whose elementBytes is 0, gives its own size.
/// @param layout The array type's layout.
/// @param length Its element count.
/// @return The bytes an object of that length takes.
[[nodiscard]] constexpr uint64_t arrayBytes(ObjectLayout const& layout, uint32_t length) noexcept
{
    auto const bytes =
        uint64_t { layout.fixedBytes } + (uint64_t { length } * uint64_t { layout.elementBytes });
    return (bytes + (ObjectAlignment - 1)) & ~uint64_t { ObjectAlignment - 1 };
}

/// The bytes of the object at @p object, whose layout is @p layout: a struct's fixed size, or an array's by
/// the length its header holds.
/// @param layout The object's layout.
/// @param object The object's first byte.
/// @return The bytes it takes.
[[nodiscard]] inline uint64_t objectBytes(ObjectLayout const& layout, std::byte const* object) noexcept
{
    if (layout.elementBytes == 0)
        return layout.fixedBytes;
    auto length = uint32_t { 0 };
    std::memcpy(&length, object + ArrayLengthOffset, sizeof(length));
    return arrayBytes(layout, length);
}

} // namespace isoline::garbagecollection
