// SPDX-License-Identifier: Apache-2.0
//
// The contract every ICacheStorage keeps, held to both: in memory, and on a directory of the in-memory file
// system.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <vector>

#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/CacheStorage.hpp>
#include <isoline/cache/testing/StorageTestSupport.hpp>

using isoline::cache::CacheKey;
using isoline::cache::StorageErrorCode;
using isoline::cache::StoredEntry;
using isoline::cache::testing::contentsOf;
using isoline::cache::testing::fileTimeAt;
using isoline::cache::testing::keyNumbered;
using isoline::cache::testing::StorageFixture;
using isoline::cache::testing::StorageKind;

namespace
{

/// @return Each storage kind in turn, as a GENERATE.
[[nodiscard]] StorageKind eachKind()
{
    return GENERATE(StorageKind::InMemory, StorageKind::Directory);
}

constexpr auto Unlimited = std::uint64_t { 1 } << 32U;

} // namespace

TEST_CASE("Storage.writeThenRead")
{
    auto const kind = eachKind();
    CAPTURE(nameOf(kind));
    auto fixture = StorageFixture { kind };
    auto const contents = contentsOf(3'000, 0x5A);
    auto const written = fixture.run(fixture.storage().write(keyNumbered(1), contents));
    REQUIRE(written.has_value());

    auto const read = fixture.run(fixture.storage().read(keyNumbered(1), Unlimited));
    REQUIRE(read.has_value());
    REQUIRE(read->has_value());
    CHECK(**read == contents);

    // No cap at all: the one byte past the cap a read asks for must not wrap to nothing.
    auto const uncapped =
        fixture.run(fixture.storage().read(keyNumbered(1), std::numeric_limits<std::uint64_t>::max()));
    REQUIRE(uncapped.has_value());
    CHECK(*uncapped == std::optional { contents });

    auto const absent = fixture.run(fixture.storage().read(keyNumbered(2), Unlimited));
    REQUIRE(absent.has_value());
    CHECK_FALSE(absent->has_value());
}

TEST_CASE("Storage.emptyEntryRoundTrips")
{
    auto fixture = StorageFixture { eachKind() };
    REQUIRE(fixture.run(fixture.storage().write(keyNumbered(1), {})).has_value());
    auto const read = fixture.run(fixture.storage().read(keyNumbered(1), 0));
    REQUIRE(read.has_value());
    REQUIRE(read->has_value());
    CHECK((*read)->empty());
}

TEST_CASE("Storage.readStopsAtTheCap")
{
    // The peak memory of the refusal is held to its bound by isoline_cache_allocation_test.
    auto fixture = StorageFixture { eachKind() };
    REQUIRE(fixture.run(fixture.storage().write(keyNumbered(1), contentsOf(1U << 20U, 0x11))).has_value());

    auto const capped = fixture.run(fixture.storage().read(keyNumbered(1), 1U << 10U));
    REQUIRE_FALSE(capped.has_value());
    CHECK(capped.error().code == StorageErrorCode::TooLarge);

    auto const exact = fixture.run(fixture.storage().read(keyNumbered(1), 1U << 20U));
    REQUIRE(exact.has_value());
    REQUIRE(exact->has_value());
    CHECK((*exact)->size() == 1U << 20U);
}

TEST_CASE("Storage.writeReplaces")
{
    auto fixture = StorageFixture { eachKind() };
    REQUIRE(fixture.run(fixture.storage().write(keyNumbered(1), contentsOf(100, 0x01))).has_value());
    REQUIRE(fixture.run(fixture.storage().write(keyNumbered(1), contentsOf(50, 0x02))).has_value());

    auto const read = fixture.run(fixture.storage().read(keyNumbered(1), Unlimited));
    REQUIRE(read.has_value());
    REQUIRE(read->has_value());
    CHECK(**read == contentsOf(50, 0x02));

    auto const scan = fixture.run(fixture.storage().scan(10));
    REQUIRE(scan.has_value());
    CHECK(scan->entryCount == 1);
    CHECK(scan->totalBytes == 50);
    CHECK(scan->foreignNames == 0);
}

TEST_CASE("Storage.removeIsIdempotent")
{
    auto fixture = StorageFixture { eachKind() };
    REQUIRE(fixture.run(fixture.storage().write(keyNumbered(1), contentsOf(10, 0x01))).has_value());
    CHECK(fixture.run(fixture.storage().remove(keyNumbered(1))).has_value());
    CHECK(fixture.run(fixture.storage().remove(keyNumbered(1))).has_value());

    auto const read = fixture.run(fixture.storage().read(keyNumbered(1), Unlimited));
    REQUIRE(read.has_value());
    CHECK_FALSE(read->has_value());
}

TEST_CASE("Storage.touchOrdersLru")
{
    auto fixture = StorageFixture { eachKind() };
    fixture.setTime(1);
    REQUIRE(fixture.run(fixture.storage().write(keyNumbered(0xA), contentsOf(10, 0x0A))).has_value());
    fixture.setTime(2);
    REQUIRE(fixture.run(fixture.storage().write(keyNumbered(0xB), contentsOf(20, 0x0B))).has_value());
    fixture.setTime(3);
    REQUIRE(fixture.run(fixture.storage().touch(keyNumbered(0xA))).has_value());

    auto const scan = fixture.run(fixture.storage().scan(2));
    REQUIRE(scan.has_value());
    CHECK(scan->oldest
          == std::vector<StoredEntry> {
              StoredEntry { .key = keyNumbered(0xB), .bytes = 20, .lastUsed = fileTimeAt(2) },
              StoredEntry { .key = keyNumbered(0xA), .bytes = 10, .lastUsed = fileTimeAt(3) },
          });
}

TEST_CASE("Storage.touchOfAnAbsentEntryIsNoFailure")
{
    // A hit's touch can race an eviction that removed the entry meanwhile.
    auto fixture = StorageFixture { eachKind() };
    CHECK(fixture.run(fixture.storage().touch(keyNumbered(7))).has_value());
    auto const scan = fixture.run(fixture.storage().scan(1));
    REQUIRE(scan.has_value());
    CHECK(scan->entryCount == 0);
}

TEST_CASE("Storage.scanCountsEverythingKeepsTheOldest")
{
    // Written youngest key first, so that neither the listing's order nor the keys' is the age order.
    auto fixture = StorageFixture { eachKind() };
    auto expectedBytes = std::uint64_t { 0 };
    for (auto const index: std::views::iota(0, 100))
    {
        fixture.setTime(1'000 + index);
        auto const size = static_cast<std::size_t>(index) + 1;
        expectedBytes += size;
        REQUIRE(fixture
                    .run(fixture.storage().write(keyNumbered(static_cast<std::uint8_t>(200 - index)),
                                                 contentsOf(size, 0x33)))
                    .has_value());
    }

    auto const scan = fixture.run(fixture.storage().scan(5));
    REQUIRE(scan.has_value());
    CHECK(scan->entryCount == 100);
    CHECK(scan->totalBytes == expectedBytes);
    auto expectedOldest = std::vector<StoredEntry> {};
    for (auto const index: std::views::iota(0, 5))
        expectedOldest.push_back(StoredEntry { .key = keyNumbered(static_cast<std::uint8_t>(200 - index)),
                                               .bytes = static_cast<std::uint64_t>(index) + 1,
                                               .lastUsed = fileTimeAt(1'000 + index) });
    CHECK(scan->oldest == expectedOldest);
}

TEST_CASE("Storage.scanOrdersEntriesOfOneAgeByKey")
{
    auto fixture = StorageFixture { eachKind() };
    fixture.setTime(5);
    for (auto const number: { 9, 3, 7, 1 })
        REQUIRE(fixture
                    .run(fixture.storage().write(keyNumbered(static_cast<std::uint8_t>(number)),
                                                 contentsOf(1, 0)))
                    .has_value());
    auto const scan = fixture.run(fixture.storage().scan(3));
    REQUIRE(scan.has_value());
    auto const keys = scan->oldest | std::views::transform(&StoredEntry::key);
    CHECK(std::vector<CacheKey>(keys.begin(), keys.end())
          == std::vector<CacheKey> { keyNumbered(1), keyNumbered(3), keyNumbered(7) });
}

TEST_CASE("Storage.scanOfNoneWantedStillCounts")
{
    auto fixture = StorageFixture { eachKind() };
    REQUIRE(fixture.run(fixture.storage().write(keyNumbered(1), contentsOf(4, 0))).has_value());
    auto const scan = fixture.run(fixture.storage().scan(0));
    REQUIRE(scan.has_value());
    CHECK(scan->entryCount == 1);
    CHECK(scan->totalBytes == 4);
    CHECK(scan->oldest.empty());
}

TEST_CASE("Storage.noTemporaryOutlivesAWrite")
{
    auto fixture = StorageFixture { eachKind() };
    REQUIRE(fixture.run(fixture.storage().write(keyNumbered(1), contentsOf(4, 0))).has_value());
    auto const removed = fixture.run(fixture.storage().removeTemporariesOlderThan(fileTimeAt(1'000'000)));
    REQUIRE(removed.has_value());
    CHECK(*removed == 0);
}
