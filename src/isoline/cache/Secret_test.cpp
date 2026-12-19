// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <new>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

#include <isoline/cache/detail/Secret.hpp>

using isoline::cache::detail::SecretBuffer;
using isoline::cache::detail::SecretBytes;

namespace
{

using Secret = SecretBytes<32>;

[[nodiscard]] bool allZero(std::span<std::byte const> bytes)
{
    return std::ranges::all_of(bytes, [](std::byte byte) { return byte == std::byte { 0 }; });
}

void fillWith(std::span<std::byte> bytes, std::byte value)
{
    std::ranges::fill(bytes, value);
}

} // namespace

TEST_CASE("Secret.isMoveOnly")
{
    static_assert(!std::is_copy_constructible_v<Secret>);
    static_assert(!std::is_copy_assignable_v<Secret>);
    static_assert(std::is_nothrow_move_constructible_v<Secret>);
    static_assert(std::is_nothrow_move_assignable_v<Secret>);
    static_assert(!std::is_copy_constructible_v<SecretBuffer>);
    static_assert(!std::is_copy_assignable_v<SecretBuffer>);
    static_assert(std::is_nothrow_move_constructible_v<SecretBuffer>);
    static_assert(std::is_nothrow_move_assignable_v<SecretBuffer>);
    CHECK(allZero(Secret {}.bytes()));
}

TEST_CASE("Secret.wipesItsBytes")
{
    // The secret lives in storage this case owns, so what is left of it is readable as that storage.
    alignas(Secret) auto storage = std::array<std::byte, sizeof(Secret)> {};
    auto* secret = ::new (storage.data()) Secret {};
    fillWith(secret->bytes(), std::byte { 0x5a });
    REQUIRE_FALSE(allZero(storage));

    SECTION("on drop")
    {
        secret->~Secret();
        CHECK(allZero(storage));
    }
    SECTION("when moved from")
    {
        auto const moved = Secret { std::move(*secret) };
        CHECK(allZero(storage));
        CHECK(std::ranges::all_of(moved.bytes(), [](std::byte byte) { return byte == std::byte { 0x5a }; }));
        secret->~Secret();
    }
    SECTION("when moved from by assignment")
    {
        auto target = Secret {};
        fillWith(target.bytes(), std::byte { 0x11 });
        target = std::move(*secret);
        CHECK(allZero(storage));
        CHECK(std::ranges::all_of(target.bytes(), [](std::byte byte) { return byte == std::byte { 0x5a }; }));
        secret->~Secret();
    }
}

TEST_CASE("SecretBuffer.wipesItsBytes")
{
    auto bytes = std::vector<std::byte>(48, std::byte { 0x5a });
    auto const* const data = bytes.data();
    alignas(SecretBuffer) auto storage = std::array<std::byte, sizeof(SecretBuffer)> {};
    auto* buffer = ::new (storage.data()) SecretBuffer { std::move(bytes) };
    REQUIRE(buffer->bytes().data() == data);

    SECTION("when moved from, it hands its buffer over and holds nothing")
    {
        auto moved = SecretBuffer { std::move(*buffer) };
        CHECK(buffer->bytes().empty());
        CHECK(moved.bytes().data() == data);
        auto assigned = SecretBuffer { std::vector<std::byte>(4, std::byte { 1 }) };
        assigned = std::move(moved);
        CHECK(assigned.bytes().data() == data);
        buffer->~SecretBuffer();
    }
}
