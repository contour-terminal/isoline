// SPDX-License-Identifier: Apache-2.0
#include <isoline/garbagecollection/ObjectLayout.hpp>

#include <core/Assert.hpp>

#include <cstdint>
#include <variant>

#include <isoline/garbagecollection/StorageTypes.hpp>

namespace isoline::garbagecollection
{

namespace
{
    /// @p offset rounded up to a multiple of @p alignment, a power of two.
    [[nodiscard]] constexpr uint32_t alignUp(uint32_t offset, uint32_t alignment) noexcept
    {
        return (offset + (alignment - 1)) & ~(alignment - 1);
    }

    /// A struct's layout: its fields in declaration order, each at its storage kind's alignment; a struct
    /// of at most 10'000 fields (DecodeLimits) of at most 16 bytes each stays far below 2^32 bytes.
    [[nodiscard]] ObjectLayout structLayout(binary::StructType const& type)
    {
        auto layout = ObjectLayout { .headerBytes = ObjectHeaderBytes };
        layout.fieldOffsets.reserve(type.fields.size());
        auto offset = ObjectHeaderBytes;
        for (auto const& field: type.fields)
        {
            auto const kind = storageKindOf(field.storage);
            auto const& row = storageRowOf(kind);
            offset = alignUp(offset, row.alignment);
            layout.fieldOffsets.push_back(offset);
            if (kind == StorageKind::Ref)
                layout.referenceFieldOffsets.push_back(offset);
            offset += row.bytes;
        }
        layout.fixedBytes = alignUp(offset, ObjectAlignment);
        return layout;
    }

    /// An array's layout: its header, then its elements.
    [[nodiscard]] ObjectLayout arrayLayout(binary::ArrayType const& type)
    {
        auto const kind = storageKindOf(type.element.storage);
        return ObjectLayout { .headerBytes = ArrayHeaderBytes,
                              .fixedBytes = ArrayHeaderBytes,
                              .elementBytes = storageRowOf(kind).bytes,
                              .elementKind = kind };
    }
} // namespace

// Out of line, so that the interface's vtable has one home.
IObjectLayouts::~IObjectLayouts() = default;

ObjectLayout layoutOf(binary::CompositeType const& type)
{
    if (auto const* const structure = std::get_if<binary::StructType>(&type))
        return structLayout(*structure);
    auto const* const array = std::get_if<binary::ArrayType>(&type);
    Require(array != nullptr);
    return arrayLayout(*array);
}

} // namespace isoline::garbagecollection
