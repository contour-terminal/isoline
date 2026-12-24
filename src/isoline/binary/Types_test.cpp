// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/validate/Subtyping.hpp>

using isoline::binary::AbstractHeapType;
using isoline::binary::ArrayType;
using isoline::binary::asFuncType;
using isoline::binary::concreteRef;
using isoline::binary::Finality;
using isoline::binary::forEachTypeIndex;
using isoline::binary::FuncType;
using isoline::binary::I32;
using isoline::binary::mapTypeIndices;
using isoline::binary::MemoryType;
using isoline::binary::Mutability;
using isoline::binary::Nullable;
using isoline::binary::PackedType;
using isoline::binary::Sharing;
using isoline::binary::StructType;
using isoline::binary::SubType;
using isoline::binary::ValueType;

namespace
{

/// The heaps GC adds, each with the top of its hierarchy and its rank there.
struct GarbageCollectionHeap
{
    AbstractHeapType kind;
    isoline::validate::HeapRank rank;
};

constexpr auto GarbageCollectionHeaps = std::to_array<GarbageCollectionHeap>({
    { .kind = AbstractHeapType::Any, .rank = isoline::validate::HeapRank::Top },
    { .kind = AbstractHeapType::Eq, .rank = isoline::validate::HeapRank::Abstract },
    { .kind = AbstractHeapType::I31, .rank = isoline::validate::HeapRank::Abstract },
    { .kind = AbstractHeapType::Struct, .rank = isoline::validate::HeapRank::Abstract },
    { .kind = AbstractHeapType::Array, .rank = isoline::validate::HeapRank::Abstract },
    { .kind = AbstractHeapType::None, .rank = isoline::validate::HeapRank::Bottom },
});

/// Whether every heap GC adds has its HeapTable row, in the any hierarchy at its rank, and Concrete
/// stays the last enumerator.
consteval bool heapTableHasEveryGarbageCollectionHeap()
{
    for (auto const& heap: GarbageCollectionHeaps)
    {
        auto const& row = isoline::validate::heapRow(heap.kind);
        if (row.kind != heap.kind || row.top != AbstractHeapType::Any || row.rank != heap.rank)
            return false;
    }
    return isoline::binary::LastAbstractHeapType == AbstractHeapType::Concrete;
}

} // namespace

TEST_CASE("Types.subTypeDefaultsToFinalFunction")
{
    auto const type = SubType {};
    CHECK(type.finality == Finality::Final);
    CHECK_FALSE(type.supertype.has_value());
    REQUIRE(std::holds_alternative<FuncType>(type.composite));
    CHECK(std::get<FuncType>(type.composite) == FuncType {});
    auto const* const function = asFuncType(type);
    REQUIRE(function != nullptr);
    CHECK(*function == FuncType {});
    STATIC_CHECK(Finality {} == Finality::Open);
    STATIC_CHECK(PackedType {} == PackedType::None);
}

TEST_CASE("Types.asFuncTypeIsNullForStructAndArray")
{
    auto const function = SubType { .composite = FuncType { .params = { I32 }, .results = {} } };
    REQUIRE(asFuncType(function) != nullptr);
    CHECK(asFuncType(function)->params.size() == 1);
    CHECK(asFuncType(SubType { .composite = StructType {} }) == nullptr);
    CHECK(asFuncType(SubType { .composite = ArrayType {} }) == nullptr);
    CHECK(ArrayType {}.element.mutability == Mutability::Const);
}

TEST_CASE("Types.heapTableHasEveryGcHeap")
{
    STATIC_CHECK(heapTableHasEveryGarbageCollectionHeap());
}

namespace
{

/// A field storing @p value, mutable.
isoline::binary::FieldType fieldOf(isoline::binary::ValueType value)
{
    return isoline::binary::FieldType { .storage = { .packed = PackedType::None, .value = value },
                                        .mutability = Mutability::Var };
}

/// A packed i8 field whose unused value names type @p index: what a mapping must leave alone.
isoline::binary::FieldType packedFieldNaming(uint32_t index)
{
    return isoline::binary::FieldType { .storage = { .packed = PackedType::I8,
                                                     .value = concreteRef(index, Nullable::Yes) },
                                        .mutability = Mutability::Const };
}

/// Maps every type index to itself plus 100.
constexpr auto PlusHundred = [](uint32_t index) {
    return index + 100;
};

} // namespace

TEST_CASE("Types.partitionsTypes")
{
    using isoline::binary::partitionsTypes;
    using isoline::binary::RecursionGroup;
    auto const partitions = [](std::vector<RecursionGroup> const& groups, std::size_t typeCount) {
        return partitionsTypes(groups, typeCount);
    };
    CHECK(partitions({}, 0));
    CHECK(partitions({ { .first = 0, .count = 2 }, { .first = 2, .count = 0 }, { .first = 2, .count = 1 } },
                     3));
    CHECK_FALSE(partitions({ { .first = 0, .count = 2 } }, 3)); // a type left over
    CHECK_FALSE(partitions({ { .first = 0, .count = 4 } }, 3)); // past the types
    CHECK_FALSE(partitions({ { .first = 0, .count = 1 }, { .first = 2, .count = 1 } }, 3)); // a gap
    CHECK_FALSE(partitions({ { .first = 1, .count = 2 } }, 3));                             // not from 0
}

TEST_CASE("Types.mapTypeIndicesOfSubType")
{
    SECTION("supertype")
    {
        auto const mapped =
            mapTypeIndices(SubType { .finality = Finality::Open, .supertype = 3 }, PlusHundred);
        CHECK(mapped.supertype == 103);
        CHECK(mapped.finality == Finality::Open);
        CHECK_FALSE(mapTypeIndices(SubType {}, PlusHundred).supertype.has_value());
        // A further supertype (multiple supertypes, which validation refuses) is mapped alike.
        auto const further = mapTypeIndices(
            SubType { .finality = Finality::Open, .supertype = 3, .furtherSupertypes = { 4, 5 } },
            PlusHundred);
        CHECK(further.furtherSupertypes == std::vector<uint32_t> { 104, 105 });
    }
    SECTION("function")
    {
        auto const mapped =
            mapTypeIndices(SubType { .composite = FuncType { .params = { concreteRef(1, Nullable::No), I32 },
                                                             .results = { concreteRef(2, Nullable::Yes) } } },
                           PlusHundred);
        REQUIRE(asFuncType(mapped) != nullptr);
        CHECK(asFuncType(mapped)->params == std::vector<ValueType> { concreteRef(101, Nullable::No), I32 });
        CHECK(asFuncType(mapped)->results == std::vector<ValueType> { concreteRef(102, Nullable::Yes) });
    }
    SECTION("struct")
    {
        auto const mapped = mapTypeIndices(
            SubType { .composite = StructType { .fields = { fieldOf(concreteRef(4, Nullable::No)),
                                                            packedFieldNaming(5),
                                                            fieldOf(I32) } } },
            PlusHundred);
        auto const& fields = std::get<StructType>(mapped.composite).fields;
        REQUIRE(fields.size() == 3);
        CHECK(fields[0] == fieldOf(concreteRef(104, Nullable::No)));
        CHECK(fields[1] == packedFieldNaming(5)); // packed: its value is unused, so never mapped
        CHECK(fields[2] == fieldOf(I32));
    }
    SECTION("array")
    {
        auto const mapped = mapTypeIndices(
            SubType { .composite = ArrayType { .element = fieldOf(concreteRef(6, Nullable::Yes)) } },
            PlusHundred);
        CHECK(std::get<ArrayType>(mapped.composite).element == fieldOf(concreteRef(106, Nullable::Yes)));
        auto const packed = mapTypeIndices(
            SubType { .composite = ArrayType { .element = packedFieldNaming(7) } }, PlusHundred);
        CHECK(std::get<ArrayType>(packed.composite).element == packedFieldNaming(7));
    }
}

TEST_CASE("Types.forEachTypeIndexOfSubType")
{
    auto const named = [](SubType const& type) {
        auto indices = std::vector<uint32_t> {};
        forEachTypeIndex(type, [&](uint32_t index) { indices.push_back(index); });
        return indices;
    };
    CHECK(named(SubType {}).empty());
    CHECK(named(SubType { .finality = Finality::Open, .supertype = 9, .furtherSupertypes = { 7, 8 } })
          == std::vector<uint32_t> { 9, 7, 8 });
    CHECK(named(SubType { .finality = Finality::Open,
                          .supertype = 9,
                          .composite = FuncType { .params = { concreteRef(1, Nullable::No), I32 },
                                                  .results = { concreteRef(2, Nullable::Yes) } } })
          == std::vector<uint32_t> { 9, 1, 2 });
    CHECK(named(SubType { .composite = StructType { .fields = { fieldOf(concreteRef(4, Nullable::No)),
                                                                packedFieldNaming(5),
                                                                fieldOf(I32) } } })
          == std::vector<uint32_t> { 4 });
    CHECK(named(SubType { .composite = ArrayType { .element = fieldOf(concreteRef(6, Nullable::Yes)) } })
          == std::vector<uint32_t> { 6 });
    CHECK(named(SubType { .composite = ArrayType { .element = packedFieldNaming(7) } }).empty());
}

TEST_CASE("Types.memoryDefaultsToUnshared")
{
    // A memory is unshared unless threads declares it shared, and zero is the unshared case, so a
    // zero-initialized type means what every memory before threads meant.
    CHECK(MemoryType {}.sharing == Sharing::Unshared);
    CHECK(MemoryType { .limits = { .min = 1, .max = 2 } }.sharing == Sharing::Unshared);
    STATIC_CHECK(static_cast<uint8_t>(Sharing::Unshared) == 0);
    STATIC_CHECK(MemoryType {}.sharing == Sharing::Unshared);
}
