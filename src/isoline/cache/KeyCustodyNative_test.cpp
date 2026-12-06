// SPDX-License-Identifier: Apache-2.0
//
// Key custody on the native file system: the cases every OS shares.
#include <core/fs/AccessScope.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <future>
#include <iostream>
#include <ranges>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <isoline/cache/KeyCustody.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/cache/testing/CacheTestSupport.hpp>
#include <isoline/testing/FileSystemFixtures.hpp>

using core::fs::DescriptorFlags;
using core::fs::OpenFlags;
using core::fs::SymlinkPolicy;
using isoline::cache::KeyCustodyConfig;
using isoline::cache::KeyFailure;
using isoline::cache::loadOrCreateKey;
using isoline::cache::MacKey;
using isoline::cache::testing::CountingRandom;
using isoline::testing::NativeFileSystemFixture;

namespace
{

/// How many times the two creators race, each time in a key directory of its own.
constexpr auto RaceRounds = 64;

/// What each creator's random source starts at: distinct, so that their keys and temporaries differ.
constexpr auto CreatorSeeds = std::to_array<std::uint8_t>({ 1, 101 });

/// How long both creators of one round may take together.
constexpr auto RaceDeadline = std::chrono::seconds { 30 };

/// One creator of a race: what it gives, and where the case waits for it.
struct Creator
{
    std::promise<std::expected<MacKey, KeyFailure>> outcome; ///< Set by the creator's thread.
    std::future<std::expected<MacKey, KeyFailure>> done;     ///< Waited on, with the deadline.
};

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
        auto creators = std::array<Creator, 2> {};
        auto threads = std::vector<std::thread> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, creators.size()))
        {
            auto& creator = creators.at(index);
            creator.done = creator.outcome.get_future();
            threads.emplace_back([&directory, &name, &arrived, &creator, seed = CreatorSeeds.at(index)] {
                creator.outcome.set_value(createInRace(directory.path(), name, seed, arrived));
            });
        }
        // Bounded: a creator that never returns ends the run here, rather than holding it to the timeout.
        auto const deadline = std::chrono::steady_clock::now() + RaceDeadline;
        for (auto& creator: creators)
        {
            if (creator.done.wait_until(deadline) != std::future_status::ready)
            {
                std::cerr << "Key.racingCreatorsAgree: a creator did not return within the deadline\n";
                std::abort();
            }
        }
        for (auto& thread: threads)
            thread.join();
        auto const first = creators[0].done.get();
        auto const second = creators[1].done.get();
        REQUIRE(first.has_value());
        REQUIRE(second.has_value());
        CHECK(first->id() == second->id());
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
