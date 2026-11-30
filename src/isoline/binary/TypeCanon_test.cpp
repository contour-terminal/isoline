// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <vector>

#include <isoline/binary/TypeCanon.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/TypeSections.hpp>

using isoline::binary::canonicalTypeIds;
using isoline::binary::concreteRef;
using isoline::binary::FieldType;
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
