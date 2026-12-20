// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/StorageTypes.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::binary::ArrayType;
using isoline::binary::CompositeType;
using isoline::binary::Extension;
using isoline::binary::FieldType;
using isoline::binary::FuncType;
using isoline::binary::PackedType;
using isoline::binary::StorageType;
using isoline::binary::StructType;
using isoline::garbagecollection::arrayBytes;
using isoline::garbagecollection::ArrayHeaderBytes;
using isoline::garbagecollection::layoutOf;
using isoline::garbagecollection::ObjectHeaderBytes;
using isoline::garbagecollection::ObjectLayout;
using isoline::garbagecollection::StorageKind;
using isoline::garbagecollection::storageKindOf;
using isoline::garbagecollection::storageRowOf;
using isoline::garbagecollection::StorageTypeTable;
using isoline::garbagecollection::unpack;

namespace
{

/// The storage type a field of @p kind declares: its row's packed type, or its value kind's type.
StorageType storageOf(StorageKind kind)
{
    auto const& row = storageRowOf(kind);
    if (row.packed != PackedType::None)
        return StorageType { .packed = row.packed };
    if (row.value == isoline::binary::ValueKind::Ref)
        return StorageType { .value = isoline::binary::FuncRef };
    return StorageType { .value = isoline::binary::ValueType { .kind = row.value } };
}

/// A struct type of fields stored as @p kinds, in order.
CompositeType structOf(std::span<StorageKind const> kinds)
{
    auto type = StructType {};
    for (auto const kind: kinds)
        type.fields.push_back(FieldType { .storage = storageOf(kind) });
    return type;
}

/// An array type of elements stored as @p kind.
CompositeType arrayOf(StorageKind kind)
{
    return ArrayType { .element = FieldType { .storage = storageOf(kind) } };
}

/// One golden row: a struct's fields, and the layout every host must give it.
struct GoldenRow
{
    std::vector<StorageKind> fields;
    std::vector<uint32_t> offsets;
    std::vector<uint32_t> references;
    uint32_t bytes;
};

} // namespace

TEST_CASE("ObjectLayout.subtypeIsPrefixOfSupertype")
{
    // Width subtyping: a subtype declares its supertype's fields, then its own. Declaration order keeps
    // every inherited field where the supertype has it, whatever the fields' sizes.
    // A fixed-seed xorshift64, so that every run and every host lays out the same types.
    auto state = uint64_t { 0x9E37'79B9'7F4A'7C15 };
    auto const next = [&state](uint64_t bound) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<int>(state % bound);
    };
    for (auto const round: std::views::iota(0, 500))
    {
        auto kinds = std::vector<StorageKind> {};
        auto const inherited = next(13);
        auto const added = next(13);
        for ([[maybe_unused]] auto const field: std::views::iota(0, inherited + added))
            kinds.push_back(static_cast<StorageKind>(next(StorageTypeTable.size())));
        auto const supertype =
            layoutOf(structOf(std::span(kinds).first(static_cast<std::size_t>(inherited))));
        auto const subtype = layoutOf(structOf(kinds));
        INFO("round " << round << ": " << inherited << " inherited, " << added << " added");
        REQUIRE(subtype.fieldOffsets.size() == kinds.size());
        CHECK(std::ranges::equal(supertype.fieldOffsets,
                                 std::span(subtype.fieldOffsets).first(supertype.fieldOffsets.size())));
        CHECK(std::ranges::equal(
            supertype.referenceFieldOffsets,
            std::span(subtype.referenceFieldOffsets).first(supertype.referenceFieldOffsets.size())));
        CHECK(subtype.fixedBytes >= supertype.fixedBytes);
    }
}

TEST_CASE("ObjectLayout.naturalAlignment")
{
    // Each kind after one i8, at the header's end: its offset is 9 rounded up to its alignment.
    auto const expected = std::to_array<std::pair<StorageKind, uint32_t>>({
        { StorageKind::I8, 9 },
        { StorageKind::I16, 10 },
        { StorageKind::I32, 12 },
        { StorageKind::I64, 16 },
        { StorageKind::F32, 12 },
        { StorageKind::F64, 16 },
        { StorageKind::V128, 16 },
        { StorageKind::Ref, 16 },
    });
    REQUIRE(expected.size() == StorageTypeTable.size());
    for (auto const& [kind, offset]: expected)
    {
        auto const kinds = std::to_array({ StorageKind::I8, kind });
        auto const layout = layoutOf(structOf(kinds));
        INFO("kind " << static_cast<int>(kind));
        CHECK(layout.headerBytes == ObjectHeaderBytes);
        CHECK(layout.fieldOffsets == std::vector<uint32_t> { 8, offset });
        CHECK(layout.fieldOffsets[1] % storageRowOf(kind).alignment == 0);
    }
}

TEST_CASE("ObjectLayout.packedSignExtension")
{
    // A packed field is stored in its own width and read back extended to an i32, by struct.get_s/_u.
    auto const layout =
        layoutOf(structOf(std::to_array({ StorageKind::I8, StorageKind::I16, StorageKind::I8 })));
    CHECK(layout.fieldOffsets == std::vector<uint32_t> { 8, 10, 12 });
    CHECK(layout.fixedBytes == 16);
    CHECK(layoutOf(arrayOf(StorageKind::I8)).elementBytes == 1);
    CHECK(layoutOf(arrayOf(StorageKind::I16)).elementBytes == 2);

    CHECK(unpack(StorageKind::I8, 0x80, Extension::Sign) == 0xFFFF'FF80);
    CHECK(unpack(StorageKind::I8, 0x80, Extension::Zero) == 0x80);
    CHECK(unpack(StorageKind::I8, 0x7F, Extension::Sign) == 0x7F);
    CHECK(unpack(StorageKind::I16, 0x8000, Extension::Sign) == 0xFFFF'8000);
    CHECK(unpack(StorageKind::I16, 0x8000, Extension::Zero) == 0x8000);
    CHECK(unpack(StorageKind::I16, 0x7FFF, Extension::Sign) == 0x7FFF);
    // Bits above the width are not the field's: they are ignored.
    CHECK(unpack(StorageKind::I8, 0x1FF, Extension::Zero) == 0xFF);
    CHECK(unpack(StorageKind::I8, 0x1FF, Extension::Sign) == 0xFFFF'FFFF);
    CHECK(unpack(StorageKind::I16, 0xF'7FFF, Extension::Sign) == 0x7FFF);
}

TEST_CASE("ObjectLayout.sizesRoundToEight")
{
    for (auto const& row: StorageTypeTable)
        for (auto const count: std::views::iota(std::size_t { 0 }, std::size_t { 9 }))
        {
            auto const kinds = std::vector<StorageKind>(count, row.kind);
            INFO("kind " << static_cast<int>(row.kind) << " x" << count);
            CHECK(layoutOf(structOf(kinds)).fixedBytes % 8 == 0);
            CHECK(arrayBytes(layoutOf(arrayOf(row.kind)), static_cast<uint32_t>(count)) % 8 == 0);
        }
    auto const bytes = layoutOf(arrayOf(StorageKind::I8));
    CHECK(bytes.headerBytes == ArrayHeaderBytes);
    CHECK(bytes.fixedBytes == ArrayHeaderBytes);
    CHECK(bytes.elementKind == StorageKind::I8);
    CHECK(bytes.fieldOffsets.empty());
    CHECK(arrayBytes(bytes, 0) == 16);
    CHECK(arrayBytes(bytes, 1) == 24);
    CHECK(arrayBytes(bytes, 8) == 24);
    CHECK(arrayBytes(bytes, 9) == 32);
    CHECK(arrayBytes(layoutOf(arrayOf(StorageKind::I16)), 3) == 24);
    // A struct's layout has no elements: its size is its own.
    auto const structure = layoutOf(structOf(std::to_array({ StorageKind::I8 })));
    CHECK(structure.elementBytes == 0);
    CHECK(arrayBytes(structure, 1'000) == 16);
}

TEST_CASE("ObjectLayout.sameOnEveryHost")
{
    // The layout is the heap's, so the limit charges equal bytes on every engine and host: computed
    // by hand from D3, never from the code, and checked on libstdc++, libc++ and the MSVC STL alike.
    using enum StorageKind;
    auto const golden = std::to_array<GoldenRow>({
        { .fields = {}, .offsets = {}, .references = {}, .bytes = 8 },
        { .fields = { I8 }, .offsets = { 8 }, .references = {}, .bytes = 16 },
        { .fields = { I16 }, .offsets = { 8 }, .references = {}, .bytes = 16 },
        { .fields = { I32 }, .offsets = { 8 }, .references = {}, .bytes = 16 },
        { .fields = { I64 }, .offsets = { 8 }, .references = {}, .bytes = 16 },
        { .fields = { F32 }, .offsets = { 8 }, .references = {}, .bytes = 16 },
        { .fields = { F64 }, .offsets = { 8 }, .references = {}, .bytes = 16 },
        { .fields = { V128 }, .offsets = { 8 }, .references = {}, .bytes = 24 },
        { .fields = { Ref }, .offsets = { 8 }, .references = { 8 }, .bytes = 16 },
        { .fields = { I8, I32 }, .offsets = { 8, 12 }, .references = {}, .bytes = 16 },
        { .fields = { I8, I64 }, .offsets = { 8, 16 }, .references = {}, .bytes = 24 },
        { .fields = { I8, I16, I8, I32 }, .offsets = { 8, 10, 12, 16 }, .references = {}, .bytes = 24 },
        { .fields = { I32, V128 }, .offsets = { 8, 16 }, .references = {}, .bytes = 32 },
        { .fields = { I8, V128, I8 }, .offsets = { 8, 16, 32 }, .references = {}, .bytes = 40 },
        { .fields = { Ref, I8, Ref }, .offsets = { 8, 16, 24 }, .references = { 8, 24 }, .bytes = 32 },
        { .fields = { I16, I16, I16, I16, I64 },
          .offsets = { 8, 10, 12, 14, 16 },
          .references = {},
          .bytes = 24 },
        { .fields = { F32, F64, F32 }, .offsets = { 8, 16, 24 }, .references = {}, .bytes = 32 },
        { .fields = { I8, I8, I8, I8, I8, I8, I8, I8, I8 },
          .offsets = { 8, 9, 10, 11, 12, 13, 14, 15, 16 },
          .references = {},
          .bytes = 24 },
        { .fields = { V128, V128, Ref }, .offsets = { 8, 24, 40 }, .references = { 40 }, .bytes = 48 },
        { .fields = { I32, I8, I16, F64, Ref, V128, I8 },
          .offsets = { 8, 12, 14, 16, 24, 32, 48 },
          .references = { 24 },
          .bytes = 56 },
    });
    for (auto const [index, row]: core::views::enumerate(golden))
    {
        INFO("golden row " << index);
        auto const layout = layoutOf(structOf(row.fields));
        CHECK(layout.headerBytes == ObjectHeaderBytes);
        CHECK(layout.fieldOffsets == row.offsets);
        CHECK(layout.referenceFieldOffsets == row.references);
        CHECK(layout.fixedBytes == row.bytes);
        CHECK(layout.elementBytes == 0);
    }
}

TEST_CASE("ObjectLayout.v128AlignedToEight")
{
    // D3: a v128 is aligned to 8, so it follows the header directly; 16-alignment would put it at 16.
    auto const alone = layoutOf(structOf(std::to_array({ StorageKind::V128 })));
    CHECK(alone.fieldOffsets == std::vector<uint32_t> { 8 });
    CHECK(alone.fixedBytes == 24);
    auto const array = layoutOf(arrayOf(StorageKind::V128));
    CHECK(array.elementKind == StorageKind::V128);
    CHECK(array.elementBytes == 16);
    CHECK(arrayBytes(array, 1) == 32);
    CHECK(storageRowOf(StorageKind::V128).alignment == 8);
    CHECK(storageRowOf(StorageKind::V128).bytes == 16);
}

TEST_CASE("ObjectLayout.equalLayoutsCompareEqual")
{
    auto const kinds = std::to_array({ StorageKind::Ref, StorageKind::I8 });
    CHECK(layoutOf(structOf(kinds)) == layoutOf(structOf(kinds)));
    CHECK_FALSE(layoutOf(structOf(kinds)) == layoutOf(arrayOf(StorageKind::Ref)));
}

TEST_CASE("StorageTypes.everyRowExercised")
{
    // Each row is reached from the storage type that declares it, and lays a field out at its size.
    for (auto const& row: StorageTypeTable)
    {
        INFO("kind " << static_cast<int>(row.kind));
        CHECK(storageKindOf(storageOf(row.kind)) == row.kind);
        CHECK(isoline::binary::unpackedType(storageOf(row.kind)).kind == row.value);
        auto const kinds = std::to_array({ row.kind, StorageKind::I8 });
        auto const layout = layoutOf(structOf(kinds));
        CHECK(layout.fieldOffsets[1] == ObjectHeaderBytes + row.bytes);
        CHECK(layoutOf(arrayOf(row.kind)).elementBytes == row.bytes);
        if (row.packed != PackedType::None)
            CHECK(unpack(row.kind, 0, Extension::Sign) == 0);
    }
    // A reference of any heap type is one kind: a RefWord.
    CHECK(storageKindOf(StorageType { .value = isoline::binary::ExternRef }) == StorageKind::Ref);
}

TEST_CASE("Contract.ObjectLayout.functionTypeHasNoObjects", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = layoutOf(FuncType {});
    FAIL("SURVIVED: a function type's object layout");
}

TEST_CASE("Contract.StorageTypes.unpackOnlyPacked", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = unpack(StorageKind::I32, 0, Extension::Sign);
    FAIL("SURVIVED: an i32 unpacked as a packed field");
}
