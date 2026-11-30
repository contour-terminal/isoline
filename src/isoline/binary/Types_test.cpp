// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <variant>

#include <isoline/binary/Types.hpp>
#include <isoline/validate/Subtyping.hpp>

using isoline::binary::AbstractHeapType;
using isoline::binary::ArrayType;
using isoline::binary::asFuncType;
using isoline::binary::Finality;
using isoline::binary::FuncType;
using isoline::binary::I32;
using isoline::binary::Mutability;
using isoline::binary::PackedType;
using isoline::binary::StructType;
using isoline::binary::SubType;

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
    REQUIRE(asFuncType(type) != nullptr);
    CHECK(*asFuncType(type) == FuncType {});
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
