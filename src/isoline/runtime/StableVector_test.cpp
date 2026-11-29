// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <memory>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

#include <isoline/runtime/StableVector.hpp>

using isoline::runtime::StableVector;

TEST_CASE("StableVector.keepsEveryElementInPlaceAcrossAppends")
{
    auto elements = StableVector<std::string> {};
    CHECK(elements.empty());
    auto const& first = elements.append("first");
    auto const* const firstAddress = &first;
    // Enough appends to grow the deque by many blocks and the address vector by many reallocations.
    for (auto const index: std::views::iota(0, 10'000))
        elements.append(std::to_string(index));
    CHECK(elements.size() == 10'001);
    CHECK(&elements[0] == firstAddress);
    CHECK(elements[0] == "first");
    CHECK(elements[1] == "0");
    CHECK(elements[10'000] == "9999");
}

TEST_CASE("StableVector.appendsInAmortizedConstantTime")
{
    // A million appends reallocate the address vector about log2(10^6 / 16) times, not once per append, which
    // copied every address on every append: quadratic, 15 s for 200'000 appends.
    constexpr auto Appends = 1'000'000;
    constexpr auto MostReallocations = 20;
    auto elements = StableVector<int> {};
    auto reallocations = 0;
    auto capacity = elements.capacity();
    for (auto const index: std::views::iota(0, Appends))
    {
        elements.append(index);
        if (elements.capacity() != capacity)
        {
            capacity = elements.capacity();
            ++reallocations;
        }
        if (reallocations > MostReallocations)
            break;
    }
    CHECK(reallocations <= MostReallocations);
    CHECK(elements.size() == Appends);
}

TEST_CASE("StableVector.iteratesInIndexOrder")
{
    auto elements = StableVector<int> {};
    for (auto const value: { 3, 1, 4, 1, 5 })
        elements.append(value);
    auto seen = std::vector<int> {};
    for (auto const value: std::as_const(elements))
        seen.push_back(value);
    CHECK(seen == std::vector { 3, 1, 4, 1, 5 });
    // The index operator and iteration name the same elements.
    auto index = std::size_t { 0 };
    for (auto& value: elements)
        CHECK(&value == &elements[index++]);
}

TEST_CASE("StableVector.truncatesTheTailAndKeepsTheHead")
{
    auto elements = StableVector<std::unique_ptr<int>> {};
    for (auto const value: std::views::iota(0, 8))
        elements.append(std::make_unique<int>(value));
    auto const* const kept = &elements[2];
    elements.truncate(3);
    CHECK(elements.size() == 3);
    CHECK(&elements[2] == kept);
    CHECK(*elements[2] == 2);
    // An append after a truncation takes the next index, and the ones before it stay put.
    elements.append(std::make_unique<int>(42));
    CHECK(elements.size() == 4);
    CHECK(*elements[3] == 42);
    CHECK(&elements[2] == kept);
    elements.truncate(0);
    CHECK(elements.empty());
}

TEST_CASE("StableVector.movesWithItsElementsInPlace")
{
    auto elements = StableVector<std::string> {};
    auto const* const address = &elements.append("kept");
    auto moved = std::move(elements);
    CHECK(moved.size() == 1);
    CHECK(&moved[0] == address);
    CHECK(moved[0] == "kept");
}
