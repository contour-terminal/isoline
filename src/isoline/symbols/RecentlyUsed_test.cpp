// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <ranges>

#include <isoline/symbols/detail/RecentlyUsed.hpp>

using isoline::symbols::detail::RecentlyUsed;

TEST_CASE("RecentlyUsed.keepsTheValuesUsedLast")
{
    constexpr auto Plenty = uint64_t { 1000 };
    auto values = RecentlyUsed<uint32_t> {};
    CHECK(values.find(0) == nullptr);
    for (auto const key: std::views::iota(0U, 16U))
        values.keep(key, std::make_shared<uint32_t const>(key * 2), 10, Plenty);
    CHECK(values.size() == 16);
    CHECK(values.keptBytes() == 160);
    // The oldest is used again, so the next one goes instead.
    REQUIRE(values.find(0) != nullptr);
    CHECK(*values.find(0) == 0);
    values.keep(16, std::make_shared<uint32_t const>(32), 10, Plenty);
    CHECK(values.size() == 16);
    CHECK(values.find(1) == nullptr);
    CHECK(values.find(0) != nullptr);
    CHECK(*values.find(16) == 32);
}

TEST_CASE("RecentlyUsed.keepsNoMoreBytesThanAllowed")
{
    auto values = RecentlyUsed<uint32_t> {};
    values.keep(1, std::make_shared<uint32_t const>(1), 40, 100);
    values.keep(2, std::make_shared<uint32_t const>(2), 40, 100);
    auto const held = values.find(1);
    // Both others go for a large one, and what is still used outlives that.
    values.keep(3, std::make_shared<uint32_t const>(3), 90, 100);
    CHECK(values.size() == 1);
    CHECK(values.keptBytes() == 90);
    CHECK(*held == 1);
    // One that is too large by itself is not kept, and costs no other its place.
    values.keep(4, std::make_shared<uint32_t const>(4), 101, 100);
    CHECK(values.find(4) == nullptr);
    CHECK(values.find(3) != nullptr);
    values.trim(90);
    CHECK(values.size() == 1);
    values.trim(89);
    CHECK(values.size() == 0);
    CHECK(values.keptBytes() == 0);
}
