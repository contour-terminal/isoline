// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/binary/TypeCanon.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/TypeSections.hpp>

using isoline::binary::canonicalTypeIds;
using isoline::binary::concreteRef;
using isoline::binary::FieldType;
using isoline::binary::Finality;
using isoline::binary::FuncRef;
using isoline::binary::FuncType;
using isoline::binary::I32;
using isoline::binary::jointCanonicalTypeIds;
using isoline::binary::Mutability;
using isoline::binary::Nullable;
using isoline::binary::PackedType;
using isoline::binary::RecursionGroup;
using isoline::binary::StructType;
using isoline::binary::SubType;
using isoline::binary::TypeSection;
using isoline::binary::testing::functionSectionOf;
using isoline::binary::testing::typeSectionOf;

namespace
{

/// The canonical ids of @p types, each in a recursion group of its own.
std::vector<uint32_t> idsOf(std::vector<SubType> const& types)
{
    auto groups = std::vector<RecursionGroup> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(types.size())))
        groups.push_back(RecursionGroup { .first = index, .count = 1 });
    return canonicalTypeIds(types, groups);
}

/// A struct type of one immutable field, a nullable reference to the type at @p index.
SubType structNaming(uint32_t index)
{
    return SubType { .composite = StructType {
                         .fields = { FieldType { .storage = { .packed = PackedType::None,
                                                              .value = concreteRef(index, Nullable::Yes) },
                                                 .mutability = Mutability::Const } } } };
}

} // namespace

TEST_CASE("TypeCanon.structuralEquality")
{
    // (func), (func), (func (param (ref 0))), (func (param (ref 1))): 0 and 1 are equal, so are the
    // references to them, and so the types that take them.
    auto const types = std::vector<FuncType> {
        FuncType {},
        FuncType {},
        FuncType { .params = { concreteRef(0, Nullable::No) }, .results = {} },
        FuncType { .params = { concreteRef(1, Nullable::No) }, .results = {} },
    };
    CHECK(idsOf(typeSectionOf(types)) == std::vector<uint32_t> { 0, 0, 2, 2 });
}

TEST_CASE("TypeCanon.distinguishesWhatDiffers")
{
    auto const types = std::vector<FuncType> {
        FuncType { .params = { I32 }, .results = {} },
        FuncType { .params = {}, .results = { I32 } },                           // a result, not a param
        FuncType { .params = { concreteRef(0, Nullable::No) }, .results = {} },  // non-null
        FuncType { .params = { concreteRef(0, Nullable::Yes) }, .results = {} }, // nullable
        FuncType { .params = { concreteRef(1, Nullable::No) }, .results = {} },  // another type
        FuncType { .params = { FuncRef }, .results = {} },                       // an abstract heap
        FuncType { .params = { I32 }, .results = {} },                           // equal to 0
    };
    CHECK(idsOf(typeSectionOf(types)) == std::vector<uint32_t> { 0, 1, 2, 3, 4, 5, 0 });
    CHECK(canonicalTypeIds({}, {}).empty());
}

TEST_CASE("TypeCanon.canonicalizeDeepTypeChain")
{
    // Type i takes (ref i-1): 100 000 types, each distinct, each naming the one before. Canonical
    // ids are found in one bottom-up pass: no recursion follows the chain.
    constexpr auto Count = uint32_t { 100'000 };
    auto types = std::vector<FuncType> {};
    types.reserve(Count);
    types.push_back(FuncType {});
    for (auto const index: std::views::iota(uint32_t { 1 }, Count))
        types.push_back(FuncType { .params = { concreteRef(index - 1, Nullable::No) }, .results = {} });
    auto const ids = idsOf(typeSectionOf(types));
    REQUIRE(ids.size() == Count);
    auto expected = std::vector<uint32_t>(Count);
    for (auto const index: std::views::iota(uint32_t { 0 }, Count))
        expected[index] = index;
    CHECK(ids == expected);

    // The same chain twice over: the second copy's types are equal to the first's, link by link.
    auto doubled = types;
    doubled.push_back(FuncType {});
    for (auto const index: std::views::iota(uint32_t { 1 }, Count))
        doubled.push_back(
            FuncType { .params = { concreteRef(Count + index - 1, Nullable::No) }, .results = {} });
    auto const doubledIds = idsOf(typeSectionOf(doubled));
    REQUIRE(doubledIds.size() == std::size_t { 2 } * Count);
    CHECK(std::ranges::equal(doubledIds | std::views::drop(Count), expected));
}

TEST_CASE("TypeCanon.jointSections")
{
    // Two sections in one space: the second's indices count from its own start, and its types share
    // the first's ids when equal.
    auto const first = std::vector<FuncType> {
        FuncType { .params = { I32 }, .results = {} },
        FuncType { .params = { concreteRef(0, Nullable::Yes) }, .results = {} },
    };
    auto const second = std::vector<FuncType> {
        FuncType {},
        FuncType { .params = { I32 }, .results = {} },
        FuncType { .params = { concreteRef(1, Nullable::Yes) }, .results = {} },
        FuncType { .params = { concreteRef(0, Nullable::Yes) }, .results = {} },
    };
    auto const firstSection = functionSectionOf(first);
    auto const secondSection = functionSectionOf(second);
    auto const sections = std::vector<TypeSection> { firstSection, secondSection };
    CHECK(jointCanonicalTypeIds(sections) == std::vector<uint32_t> { 0, 1, 2, 0, 1, 5 });
}

TEST_CASE("TypeCanon.recursionGroupsCompareByPosition")
{
    // (rec (struct (field (ref null 1))) (struct (field (ref null 0)))) twice over, then a type naming
    // itself three times over, an empty group between the last two: the copies are equal position by
    // position, references into a group compared by their place in it, so no type naming itself equals
    // a type of the group of two, which names its sibling.
    auto const types = std::vector<SubType> {
        structNaming(1), structNaming(0), structNaming(3), structNaming(2),
        structNaming(4), structNaming(5), structNaming(6),
    };
    auto const groups = std::vector<RecursionGroup> {
        RecursionGroup { .first = 0, .count = 2 }, RecursionGroup { .first = 2, .count = 2 },
        RecursionGroup { .first = 4, .count = 1 }, RecursionGroup { .first = 5, .count = 1 },
        RecursionGroup { .first = 6, .count = 0 }, RecursionGroup { .first = 6, .count = 1 },
    };
    CHECK(canonicalTypeIds(types, groups) == std::vector<uint32_t> { 0, 1, 0, 1, 4, 4, 4 });
}

namespace
{

/// A final function type taking a nullable reference to the type at @p index.
SubType functionTaking(uint32_t index)
{
    return SubType { .composite =
                         FuncType { .params = { concreteRef(index, Nullable::Yes) }, .results = {} } };
}

/// An open struct type of no fields, declaring the type at @p supertype its supertype if given.
SubType openStruct(std::optional<uint32_t> supertype = std::nullopt)
{
    return SubType { .finality = Finality::Open, .supertype = supertype, .composite = StructType {} };
}

/// Recursion groups of @p counts types each, in order.
std::vector<RecursionGroup> groupsOf(std::vector<uint32_t> const& counts)
{
    auto groups = std::vector<RecursionGroup> {};
    auto first = uint32_t { 0 };
    for (auto const count: counts)
    {
        groups.push_back(RecursionGroup { .first = first, .count = count });
        first += count;
    }
    return groups;
}

} // namespace

TEST_CASE("TypeCanon.recursionGroupsEqualByPosition")
{
    // (rec (func (param (ref null 1))) (struct (field (ref null 0)))), (func), and the group again at 3:
    // the copy names its own types by their positions, so it is equal to the first position by position.
    auto const types = std::vector<SubType> {
        functionTaking(1), structNaming(0), SubType {}, functionTaking(4), structNaming(3),
    };
    auto const groups = groupsOf({ 2, 1, 2 });
    CHECK(canonicalTypeIds(types, groups) == std::vector<uint32_t> { 0, 1, 2, 0, 1 });

    // Across modules: the same group at index 0 of one type section and at index 1 of another, after an
    // equal type, has one group form, which the store interns once.
    auto const other = std::vector<SubType> { SubType {}, functionTaking(2), structNaming(1) };
    auto const toItself = [](uint32_t index) {
        return index;
    };
    CHECK(
        isoline::binary::groupForm(std::span(types), groups[0], toItself)
        == isoline::binary::groupForm(std::span(other), RecursionGroup { .first = 1, .count = 2 }, toItself));
    CHECK(isoline::binary::groupForm(std::span(types), groups[0], toItself)
          == isoline::binary::groupForm(std::span(types), groups[2], toItself));
}

TEST_CASE("TypeCanon.finalityDistinguishes")
{
    // (sub (func)), (sub final (func)), (func): a bare composite type is final, so only the last two
    // are equal; an open type may be named as a supertype, a final one may not.
    auto const types = std::vector<SubType> {
        SubType { .finality = Finality::Open, .supertype = std::nullopt, .composite = FuncType {} },
        SubType { .finality = Finality::Final, .supertype = std::nullopt, .composite = FuncType {} },
        SubType {},
    };
    CHECK(idsOf(types) == std::vector<uint32_t> { 0, 1, 1 });
}

TEST_CASE("TypeCanon.supertypeDistinguishes")
{
    // 0 and 1: (sub (struct)); 2: (sub 0 (struct)); 3: (sub 1 (struct)), equal to 2 as 1 is to 0;
    // 4: (sub (struct)) again, no supertype; 5: (sub final 0 (struct)), final.
    auto types = std::vector<SubType> {
        openStruct(), openStruct(), openStruct(0), openStruct(1), openStruct(), openStruct(0),
    };
    types[5].finality = Finality::Final;
    CHECK(idsOf(types) == std::vector<uint32_t> { 0, 0, 2, 2, 0, 5 });
    // Within a group, a supertype is named by its position: (rec (sub (struct)) (sub 0 (struct))) twice.
    auto const grouped = std::vector<SubType> { openStruct(), openStruct(0), openStruct(), openStruct(2) };
    CHECK(canonicalTypeIds(grouped, groupsOf({ 2, 2 })) == std::vector<uint32_t> { 0, 1, 0, 1 });
    // ... and differs from (rec (sub (struct)) (sub (struct))), whose second type has no supertype.
    auto const unrelated = std::vector<SubType> { openStruct(), openStruct(0), openStruct(), openStruct() };
    CHECK(canonicalTypeIds(unrelated, groupsOf({ 2, 2 })) == std::vector<uint32_t> { 0, 1, 2, 3 });
}

TEST_CASE("TypeCanon.positionInGroupDistinguishes")
{
    // (rec $a $b) and (rec $b $a), $a (func (param i32)) and $b (func): the same types, other positions.
    auto const a = SubType { .composite = FuncType { .params = { I32 }, .results = {} } };
    auto const b = SubType {};
    CHECK(canonicalTypeIds(std::vector { a, b, b, a }, groupsOf({ 2, 2 }))
          == std::vector<uint32_t> { 0, 1, 2, 3 });
    // (func) alone, then (rec (func) (func)): neither type of the group equals the type of a group of one.
    CHECK(canonicalTypeIds(std::vector { b, b, b }, groupsOf({ 1, 2 })) == std::vector<uint32_t> { 0, 1, 2 });
    // Equal shapes naming other positions: (rec (struct (ref null 0)) (struct (ref null 0))) and
    // (rec (struct (ref null 1)) (struct (ref null 1))) differ in which type of the group they name.
    auto const named =
        std::vector<SubType> { structNaming(0), structNaming(0), structNaming(3), structNaming(3) };
    CHECK(canonicalTypeIds(named, groupsOf({ 2, 2 })) == std::vector<uint32_t> { 0, 1, 2, 3 });
}

TEST_CASE("TypeCanon.hostileGroupsStayLinearithmic")
{
    // 100 000 types the lookup has to compare at length: comparisons of two types stay within
    // c * n * log2 n for each shape, never the n^2 a linear scan of the groups seen would make.
    // c = 8: each of the m groups is looked up once (try_emplace), descending a red-black tree at most
    // 2 log2 m + 1 nodes deep; each node orders the two groups both ways (libc++ asks key < node and
    // node < key at every node, libstdc++ one of them), and each order compares lexicographically, which
    // asks a < b and b < a of each position, so at most 4 * size type comparisons. The total,
    // 4 n (2 log2 m + 1), is within 8 n log2 n once log2 m + 1/2 <= log2 n, as m <= n / 2 groups of two
    // types or more make it. For groups of one (m = n) the descents stay near log2 n deep, not 2 log2 n + 1:
    // the chain measures 8.3 million comparisons under libc++, of 13.6 million.
    constexpr auto Count = uint32_t { 100'000 };
    constexpr auto Log2Count = uint64_t { 17 };
    constexpr auto Bound = uint64_t { 8 } * Count * Log2Count;
    auto const measure = [](std::vector<SubType> const& types, std::vector<RecursionGroup> const& groups) {
        auto comparisons = uint64_t { 0 };
        auto const ids = canonicalTypeIds(types, groups, comparisons);
        REQUIRE(ids.size() == types.size());
        return std::pair { ids, comparisons };
    };

    SECTION("groups that differ only in their last type")
    {
        // 1 000 groups of 100: 99 equal types, then a type naming the previous group's first type.
        constexpr auto Size = uint32_t { 100 };
        auto types = std::vector<SubType> {};
        types.reserve(Count);
        for (auto const group: std::views::iota(uint32_t { 0 }, Count / Size))
        {
            for ([[maybe_unused]] auto const position: std::views::iota(uint32_t { 1 }, Size))
                types.push_back(SubType {});
            types.push_back(group == 0 ? SubType { .composite = StructType {} }
                                       : functionTaking((group - 1) * Size));
        }
        auto const [ids, comparisons] = measure(types, groupsOf(std::vector(Count / Size, Size)));
        CHECK(comparisons <= Bound);
        for (auto const index: std::views::iota(uint32_t { 0 }, Count))
            REQUIRE(ids[index] == index);
    }

    SECTION("equal groups")
    {
        // 1 000 groups of 100: 99 function types, then a struct naming its own group's first type, so
        // every group equals the first, each lookup comparing two groups in full.
        constexpr auto Size = uint32_t { 100 };
        auto types = std::vector<SubType> {};
        types.reserve(Count);
        for (auto const group: std::views::iota(uint32_t { 0 }, Count / Size))
        {
            for ([[maybe_unused]] auto const position: std::views::iota(uint32_t { 1 }, Size))
                types.push_back(SubType {});
            types.push_back(structNaming(group * Size));
        }
        auto const [ids, comparisons] = measure(types, groupsOf(std::vector(Count / Size, Size)));
        CHECK(comparisons <= Bound);
        for (auto const index: std::views::iota(uint32_t { 0 }, Count))
            REQUIRE(ids[index] == index % Size);
    }

    SECTION("one group of every type")
    {
        auto const [ids, comparisons] = measure(std::vector(Count, SubType {}), groupsOf({ Count }));
        CHECK(comparisons <= Bound);
        CHECK(ids.back() == Count - 1);
    }

    SECTION("a chain of groups of one")
    {
        auto types = std::vector<SubType> { SubType {} };
        types.reserve(Count);
        for (auto const index: std::views::iota(uint32_t { 1 }, Count))
            types.push_back(functionTaking(index - 1));
        auto const [ids, comparisons] = measure(types, groupsOf(std::vector(Count, uint32_t { 1 })));
        CHECK(comparisons <= Bound);
        CHECK(ids.back() == Count - 1);
    }
}
