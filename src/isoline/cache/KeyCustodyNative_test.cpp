// SPDX-License-Identifier: Apache-2.0
//
// Key custody on the native file system: the cases every OS shares.
#include <core/fs/AccessScope.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <ranges>
#include <string>
#include <thread>
#include <vector>

#include <isoline/cache/KeyCustody.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/cache/testing/CacheTestSupport.hpp>

using core::fs::DescriptorFlags;
using core::fs::OpenFlags;
using core::fs::SymlinkPolicy;
using isoline::cache::KeyCustodyConfig;
using isoline::cache::KeyFailure;
using isoline::cache::loadOrCreateKey;
using isoline::cache::MacKey;
using isoline::cache::testing::CountingRandom;
using isoline::cache::testing::NativeFileSystemFixture;

namespace
{

/// How many times the two creators race, each time in a key directory of its own.
constexpr auto RaceRounds = 64;

/// One creator of a race: a file system and a descriptor of @p directory of its own, released together
/// with the other creator through @p arrived.
/// @return What its loadOrCreateKey() gave.
[[nodiscard]] std::expected<MacKey, KeyFailure> createInRace(std::filesystem::path const& directory,
                                                             std::string const& round,
                                                             std::uint8_t seed,
                                                             std::atomic<int>& arrived)
{
    auto fixture = NativeFileSystemFixture {};
    auto random = CountingRandom { seed };
    auto base = fixture.open(directory);
    arrived.fetch_add(1);
    while (arrived.load() < 2)
        std::this_thread::yield();
    return fixture.run(
        loadOrCreateKey(*base, { round, "isoline" }, random, fixture.clock(), KeyCustodyConfig {}));
}

} // namespace

TEST_CASE("Key.racingCreatorsAgree", "[threading]")
{
    // Two creators of one key on separate descriptors of one directory: both succeed, with the same key,
    // and neither leaves its temporary behind.
    auto const directory = core::testing::ScopedTempDir { "isoline-key-race" };
    for (auto const round: std::views::iota(0, RaceRounds))
    {
        auto const name = "round-" + std::to_string(round);
        auto arrived = std::atomic<int> { 0 };
        auto second = std::optional<std::expected<MacKey, KeyFailure>> {};
        auto thread =
            std::thread { [&] { second.emplace(createInRace(directory.path(), name, 101, arrived)); } };
        auto const first = createInRace(directory.path(), name, 1, arrived);
        thread.join();
        REQUIRE(first.has_value());
        REQUIRE(second.has_value());
        REQUIRE(second->has_value());
        CHECK(first->id() == (*second)->id());
        auto const keyDirectory = directory.path() / name / "isoline";
        auto names = std::vector<std::string> {};
        for (auto const& entry: std::filesystem::directory_iterator { keyDirectory })
            names.push_back(entry.path().filename().string());
        CHECK(names == std::vector<std::string> { "cache.key" });
    }
}

TEST_CASE("Key.nativeKeyIsOwnerOnly")
{
    auto const directory = core::testing::ScopedTempDir { "isoline-key" };
    auto fixture = NativeFileSystemFixture {};
    auto base = fixture.open(directory.path());
    auto random = CountingRandom { 1 };
    auto const key = fixture.run(
        loadOrCreateKey(*base, { "isoline", "key" }, random, fixture.clock(), KeyCustodyConfig {}));
    REQUIRE(key.has_value());
    auto opened = fixture.run(base->openAt(
        SymlinkPolicy::NoFollow, "isoline/key/cache.key", OpenFlags::None, DescriptorFlags::Read));
    REQUIRE(opened.has_value());
    auto const stat = fixture.run((*opened)->stat());
    REQUIRE(stat.has_value());
    CHECK(stat->size == MacKey::Bytes);
    CHECK(stat->access == core::fs::AccessScope::OwnerOnly);
    auto const again = fixture.run(
        loadOrCreateKey(*base, { "isoline", "key" }, random, fixture.clock(), KeyCustodyConfig {}));
    REQUIRE(again.has_value());
    CHECK(again->id() == key->id());
}
