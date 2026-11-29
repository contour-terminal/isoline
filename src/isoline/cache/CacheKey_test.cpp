// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>

#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/detail/Hex.hpp>

using isoline::cache::CacheKey;
using isoline::cache::CacheKeyHexDigits;
using isoline::cache::hashModule;
using isoline::cache::parseCacheKey;
using isoline::cache::toHex;

namespace
{

/// @return A key whose bytes count up from @p first.
[[nodiscard]] CacheKey countingKey(unsigned first)
{
    auto key = CacheKey {};
    for (auto const [index, byte]: std::views::zip(std::views::iota(first), key.value))
        byte = static_cast<std::byte>(index);
    return key;
}

/// @return @p text's bytes.
[[nodiscard]] std::span<std::byte const> bytesOf(std::string_view text) noexcept
{
    return std::as_bytes(std::span { text.data(), text.size() });
}

} // namespace

TEST_CASE("CacheKey.hashModuleIsSha256")
{
    auto const digest = hashModule(bytesOf("abc"));
    auto hex = std::string {};
    isoline::cache::detail::appendLowerHex(hex, digest);
    CHECK(hex == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST_CASE("CacheKey.toHexSpellsEveryByteInLowerCase")
{
    auto const hex = toHex(countingKey(0xE0));
    CHECK(hex.size() == CacheKeyHexDigits);
    CHECK(hex.starts_with("e0e1e2"));
    CHECK(hex.ends_with("fdfeff"));
    CHECK(std::ranges::none_of(hex, [](char digit) { return digit >= 'A' && digit <= 'F'; }));
}

TEST_CASE("CacheKey.parseIsTheInverseOfToHex")
{
    auto const key = countingKey(GENERATE(0U, 0x7FU, 0xF0U));
    auto const parsed = parseCacheKey(toHex(key));
    REQUIRE(parsed.has_value());
    CHECK(*parsed == key);
}

TEST_CASE("CacheKey.parseRefusesEveryOtherSpelling")
{
    auto const valid = toHex(countingKey(0xA0));
    auto upper = valid;
    std::ranges::transform(upper, upper.begin(), [](char digit) {
        return digit >= 'a' && digit <= 'f' ? static_cast<char>(digit - 'a' + 'A') : digit;
    });
    auto nonHex = valid;
    nonHex[CacheKeyHexDigits - 1] = 'g';
    auto const spelling = GENERATE_COPY(
        upper, valid.substr(1), valid + "0", nonHex, std::string {}, std::string(CacheKeyHexDigits, ' '));
    CAPTURE(spelling);
    CHECK_FALSE(parseCacheKey(spelling).has_value());
}

TEST_CASE("CacheKey.ordersByDigest")
{
    CHECK(countingKey(1) < countingKey(2));
    CHECK(countingKey(3) == countingKey(3));
}
