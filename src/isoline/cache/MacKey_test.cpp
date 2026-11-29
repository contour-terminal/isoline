// SPDX-License-Identifier: Apache-2.0
#include <core/Random.hpp>
#include <core/Sha256.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <new>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <isoline/cache/KeyError.hpp>
#include <isoline/cache/MacKey.hpp>

using isoline::cache::KeyError;
using isoline::cache::KeyErrorTable;
using isoline::cache::KeyId;
using isoline::cache::MacKey;

namespace
{

/// An IRandom that hands out a counter's bytes, starting at a seed, and counts what it was asked for.
class CountingRandom final: public core::IRandom
{
  public:
    explicit CountingRandom(std::uint8_t seed) noexcept: _next { seed } {}

    void fill(std::span<std::byte> out) override
    {
        ++_fills;
        _bytes += out.size();
        for (auto& byte: out)
            byte = static_cast<std::byte>(_next++);
    }

    [[nodiscard]] std::size_t fills() const noexcept { return _fills; }
    [[nodiscard]] std::size_t bytes() const noexcept { return _bytes; }

  private:
    std::uint8_t _next;
    std::size_t _fills = 0;
    std::size_t _bytes = 0;
};

[[nodiscard]] std::vector<std::byte> bytesOf(std::size_t count, std::uint8_t value)
{
    return std::vector<std::byte>(count, static_cast<std::byte>(value));
}

[[nodiscard]] bool allZero(std::span<std::byte const> bytes)
{
    return std::ranges::all_of(bytes, [](std::byte byte) { return byte == std::byte { 0 }; });
}

} // namespace

TEST_CASE("MacKey.refusesWrongSizes")
{
    for (auto const size: { std::size_t { 0 }, std::size_t { 31 }, std::size_t { 33 } })
    {
        auto const key = MacKey::fromBytes(bytesOf(size, 0x5a));
        REQUIRE_FALSE(key.has_value());
        CHECK(key.error() == KeyError::WrongSize);
    }
    CHECK(MacKey::fromBytes(bytesOf(MacKey::Bytes, 0x5a)).has_value());
}

TEST_CASE("MacKey.derivesDistinctSubkeys")
{
    auto const raw = bytesOf(MacKey::Bytes, 0x5a);
    auto const key = MacKey::fromBytes(raw);
    REQUIRE(key.has_value());
    auto const id = key->id();
    auto const tag = key->authenticate({});
    // The key id is neither the MAC subkey's output nor the raw key: neither reveals the other.
    CHECK_FALSE(std::ranges::equal(id, std::span { tag }.first(id.size())));
    CHECK_FALSE(std::ranges::equal(id, std::span { raw }.first(id.size())));
    // D5's derivations, spelled out: both subkeys come from the raw key, each under its own label.
    auto const label = [](std::string_view text) {
        return std::as_bytes(std::span { text.data(), text.size() });
    };
    auto const idDigest = core::hmacSha256(raw, label("isoline-key-id-v1"));
    CHECK(std::ranges::equal(id, std::span { idDigest }.first(id.size())));
    auto const macKey = core::hmacSha256(raw, label("isoline-object-mac-v1"));
    auto const message = bytesOf(5, 0x17);
    CHECK(key->authenticate(message) == core::hmacSha256(macKey, message));
    // Derived, so deterministic: the same bytes give the same key.
    auto const again = MacKey::fromBytes(raw);
    REQUIRE(again.has_value());
    CHECK(again->id() == id);
    CHECK(again->authenticate({}) == tag);
    // And keyed: other bytes give another id and another tag.
    auto const other = MacKey::fromBytes(bytesOf(MacKey::Bytes, 0x5b));
    REQUIRE(other.has_value());
    CHECK(other->id() != id);
    CHECK(other->authenticate({}) != tag);
}

TEST_CASE("MacKey.generateUsesTheInjectedRandom")
{
    auto random = CountingRandom { 1 };
    auto const first = MacKey::generate(random);
    CHECK(random.fills() == 1);
    CHECK(random.bytes() == MacKey::Bytes);
    auto const second = MacKey::generate(random);
    CHECK(random.fills() == 2);
    CHECK(first.id() != second.id());
}

TEST_CASE("MacKey.isMoveOnly")
{
    static_assert(!std::is_copy_constructible_v<MacKey>);
    static_assert(!std::is_copy_assignable_v<MacKey>);
    static_assert(std::is_nothrow_move_constructible_v<MacKey>);
    static_assert(std::is_nothrow_move_assignable_v<MacKey>);
    auto random = CountingRandom { 7 };
    auto original = MacKey::generate(random);
    auto const id = original.id();
    auto moved = std::move(original);
    CHECK(moved.id() == id);
}

TEST_CASE("MacKey.wipesItsBytes")
{
    // The key lives in storage this case owns, so what is left of it after a move or a destructor is
    // readable as the bytes of that storage.
    auto random = CountingRandom { 9 };
    alignas(MacKey) auto storage = std::array<std::byte, sizeof(MacKey)> {};
    auto* key = ::new (storage.data()) MacKey { MacKey::generate(random) };
    REQUIRE_FALSE(allZero(storage));

    SECTION("on drop")
    {
        key->~MacKey();
        CHECK(allZero(storage));
    }
    SECTION("when moved from")
    {
        auto const id = key->id();
        auto const moved = MacKey { std::move(*key) };
        CHECK(allZero(storage));
        CHECK(moved.id() == id);
        key->~MacKey();
    }
    SECTION("when assigned over and when moved from by assignment")
    {
        auto target = MacKey::generate(random);
        alignas(MacKey) auto targetStorage = std::array<std::byte, sizeof(MacKey)> {};
        auto* assigned = ::new (targetStorage.data()) MacKey { std::move(target) };
        auto const id = key->id();
        *assigned = std::move(*key);
        CHECK(allZero(storage));
        CHECK(assigned->id() == id);
        assigned->~MacKey();
        CHECK(allZero(targetStorage));
        key->~MacKey();
    }
}

TEST_CASE("KeyError.everyErrorHasAReason")
{
    for (auto const& row: KeyErrorTable)
        CHECK_FALSE(row.reason.empty());
    CHECK(isoline::cache::reasonOf(KeyError::ForeignOwner) == "owned by another user");
    CHECK(isoline::cache::reasonOf(KeyError::Exposed) == "readable or writable by others");
}
