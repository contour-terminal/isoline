// SPDX-License-Identifier: Apache-2.0
#include <core/async/Task.hpp>
#include <core/platform/Clock.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/cache/BuildIdentity.hpp>
#include <isoline/cache/Cache.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/CacheStorage.hpp>
#include <isoline/cache/DirectoryCacheStorage.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/InMemoryCacheStorage.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/cache/testing/CacheTestSupport.hpp>
#include <isoline/cache/testing/PlatformFacts.hpp>
#include <isoline/cache/testing/SealWithBuild.hpp>
#include <isoline/cache/testing/StorageTestSupport.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/testing/FileSystemFixtures.hpp>

using isoline::api::EngineIdentity;
using isoline::cache::Cache;
using isoline::cache::CacheConfig;
using isoline::cache::CacheKey;
using isoline::cache::CoreModuleSource;
using isoline::cache::DirectoryCacheStorage;
using isoline::cache::EmbeddedCoreModuleSource;
using isoline::cache::EnvelopeMacBytes;
using isoline::cache::HousekeepingStep;
using isoline::cache::ICacheStorage;
using isoline::cache::LookupResult;
using isoline::cache::MacKey;
using isoline::cache::Miss;
using isoline::cache::MissReason;
using isoline::cache::ObjectContents;
using isoline::cache::StorageError;
using isoline::cache::StorageErrorCode;
using isoline::cache::StorageScan;
using isoline::cache::StoreOutcome;
using isoline::cache::VerifiedObject;
using isoline::cache::testing::CountingRandom;
using isoline::cache::testing::keyNumbered;
using isoline::cache::testing::StorageFixture;
using isoline::cache::testing::StorageKind;
using isoline::testing::NativeFileSystemFixture;

namespace
{

/// More than any entry these cases read.
constexpr auto Unlimited = std::uint64_t { 1 } << 32U;

/// @return A key whose secret is @p fill in every byte.
[[nodiscard]] MacKey keyOf(std::uint8_t fill)
{
    auto secret = std::array<std::byte, MacKey::Bytes> {};
    secret.fill(std::byte { fill });
    auto key = MacKey::fromBytes(secret);
    REQUIRE(key.has_value());
    return std::move(*key);
}

/// @return The identity of a compiled engine for arm64's baseline.
[[nodiscard]] EngineIdentity compiledIdentity()
{
    return isoline::api::identityOf(isoline::api::IdentityInputs {
        .engine = isoline::api::ExecutionEngine::Compiled,
        .target = { .architecture = isoline::compiler::machine::Architecture::Arm64,
                    .abi = isoline::compiler::machine::OperatingSystemAbi::SystemV },
    });
}

/// @return The source of a component's embedded core module @p ordinal: one key per ordinal, no module bytes.
[[nodiscard]] EmbeddedCoreModuleSource embeddedSource(std::uint32_t ordinal)
{
    auto componentHash = isoline::cache::Digest {};
    componentHash.fill(std::byte { 0xC0 });
    return EmbeddedCoreModuleSource { .componentHash = componentHash, .ordinal = ordinal };
}

/// @return The contents of embedded module @p ordinal with a payload of @p payloadBytes.
[[nodiscard]] ObjectContents contentsOf(std::uint32_t ordinal, std::size_t payloadBytes)
{
    return ObjectContents {
        .source = embeddedSource(ordinal),
        .identity = compiledIdentity(),
        .moduleBytes = {},
        .payload = std::vector<std::byte>(payloadBytes, std::byte { 0x5A }),
    };
}

/// @return The contents of embedded module @p ordinal whose sealed object is exactly @p objectBytes long.
[[nodiscard]] ObjectContents contentsSealedTo(Cache const& cache,
                                              std::uint32_t ordinal,
                                              std::size_t objectBytes)
{
    auto const empty = cache.seal(contentsOf(ordinal, 0));
    return contentsOf(ordinal, objectBytes - empty.bytes().size());
}

/// @return The bytes of @p object, as a storage write takes them.
[[nodiscard]] std::vector<std::byte> copyOf(VerifiedObject const& object)
{
    return { object.bytes().begin(), object.bytes().end() };
}

/// @return The reason of @p result, a miss.
[[nodiscard]] std::optional<MissReason> missOf(LookupResult const& result)
{
    if (auto const* const miss = std::get_if<Miss>(&result))
        return miss->reason;
    return std::nullopt;
}

/// @return Whether @p result is a hit on an object of @p source.
[[nodiscard]] bool hitsSource(LookupResult const& result, isoline::cache::ModuleSource const& source)
{
    auto const* const object = std::get_if<VerifiedObject>(&result);
    return object != nullptr && object->view().source == source;
}

/// A storage every operation of which fails.
class FailingStorage final: public ICacheStorage
{
  public:
    [[nodiscard]] core::async::Task<std::expected<std::optional<std::vector<std::byte>>, StorageError>> read(
        CacheKey /*key*/, std::uint64_t /*maxBytes*/) override
    {
        co_return std::unexpected { failure() };
    }
    [[nodiscard]] core::async::Task<std::expected<void, StorageError>> write(
        CacheKey /*key*/, std::vector<std::byte> /*bytes*/) override
    {
        co_return std::unexpected { failure() };
    }
    [[nodiscard]] core::async::Task<std::expected<void, StorageError>> touch(CacheKey /*key*/) override
    {
        co_return std::unexpected { failure() };
    }
    [[nodiscard]] core::async::Task<std::expected<void, StorageError>> remove(CacheKey /*key*/) override
    {
        co_return std::unexpected { failure() };
    }
    [[nodiscard]] core::async::Task<std::expected<StorageScan, StorageError>> scan(
        std::uint32_t /*oldestWanted*/) override
    {
        co_return std::unexpected { failure() };
    }
    [[nodiscard]] core::async::Task<std::expected<std::uint32_t, StorageError>> removeTemporariesOlderThan(
        core::fs::FileTime /*cutoff*/) override
    {
        co_return std::unexpected { failure() };
    }

  private:
    [[nodiscard]] static StorageError failure()
    {
        return StorageError { .code = StorageErrorCode::Io, .path = {}, .cause = {} };
    }
};

/// What a ScriptedStorage refuses.
enum class Refusal : std::uint8_t
{
    None,             ///< Nothing: every operation is the in-memory storage's.
    Reads,            ///< Every read fails.
    ContendedRemoves, ///< Every remove is refused as Contended: another program holds the entry open.
    Housekeeping,     ///< Every touch, scan and sweep of temporaries fails; reads and writes go on.
};

/// The in-memory storage, with one kind of operation refused, counting scans and removes.
class ScriptedStorage final: public ICacheStorage
{
  public:
    ScriptedStorage(core::platform::IWallClock const& clock, Refusal refusal):
        _storage { clock }, _refusal { refusal }
    {
    }

    [[nodiscard]] core::async::Task<std::expected<std::optional<std::vector<std::byte>>, StorageError>> read(
        CacheKey key, std::uint64_t maxBytes) override
    {
        if (_refusal == Refusal::Reads)
            co_return std::unexpected { StorageError {
                .code = StorageErrorCode::Io, .path = {}, .cause = {} } };
        co_return co_await _storage.read(key, maxBytes);
    }
    [[nodiscard]] core::async::Task<std::expected<void, StorageError>> write(
        CacheKey key, std::vector<std::byte> bytes) override
    {
        lastWrite = bytes.data();
        return _storage.write(key, std::move(bytes));
    }
    [[nodiscard]] core::async::Task<std::expected<void, StorageError>> touch(CacheKey key) override
    {
        if (_refusal == Refusal::Housekeeping)
            co_return std::unexpected { StorageError {
                .code = StorageErrorCode::Io, .path = {}, .cause = {} } };
        co_return co_await _storage.touch(key);
    }
    [[nodiscard]] core::async::Task<std::expected<void, StorageError>> remove(CacheKey key) override
    {
        ++removes;
        if (_refusal == Refusal::ContendedRemoves)
            co_return std::unexpected { StorageError {
                .code = StorageErrorCode::Contended, .path = {}, .cause = {} } };
        co_return co_await _storage.remove(key);
    }
    [[nodiscard]] core::async::Task<std::expected<StorageScan, StorageError>> scan(
        std::uint32_t oldestWanted) override
    {
        ++scans;
        if (_refusal == Refusal::Housekeeping)
            co_return std::unexpected { StorageError {
                .code = StorageErrorCode::Io, .path = {}, .cause = {} } };
        co_return co_await _storage.scan(oldestWanted);
    }
    [[nodiscard]] core::async::Task<std::expected<std::uint32_t, StorageError>> removeTemporariesOlderThan(
        core::fs::FileTime cutoff) override
    {
        if (_refusal == Refusal::Housekeeping)
            co_return std::unexpected { StorageError {
                .code = StorageErrorCode::Io, .path = {}, .cause = {} } };
        co_return co_await _storage.removeTemporariesOlderThan(cutoff);
    }

    int scans = 0;                        ///< How many scans were made.
    int removes = 0;                      ///< How many removes were asked for.
    std::byte const* lastWrite = nullptr; ///< The buffer of the latest write, to tell a copy from a move.

  private:
    isoline::cache::InMemoryCacheStorage _storage; ///< What it forwards to.
    Refusal _refusal;                              ///< What it refuses.
};

/// A Cache over a storage of the fixture's, with a clock of its own for stale temporaries.
struct CacheCase
{
    explicit CacheCase(StorageKind kind = StorageKind::InMemory,
                       CacheConfig config = {},
                       std::uint8_t key = 1):
        fixture { kind }, cache { fixture.storage(), keyOf(key), clock, config }
    {
    }

    /// @return Whether the storage holds an entry of @p key.
    [[nodiscard]] bool holds(CacheKey key)
    {
        auto const read = fixture.run(fixture.storage().read(key, Unlimited));
        REQUIRE(read.has_value());
        return read->has_value();
    }

    /// @return The storage's entries' total.
    [[nodiscard]] std::uint64_t totalBytes()
    {
        auto const scan = fixture.run(fixture.storage().scan(1));
        REQUIRE(scan.has_value());
        return scan->totalBytes;
    }

    StorageFixture fixture;                ///< The storage.
    core::platform::ManualWallClock clock; ///< The cache's clock.
    Cache cache;                           ///< The cache under test.
};

} // namespace

TEST_CASE("Cache.missThenHit")
{
    auto test = CacheCase {};
    auto const key = test.cache.keyFor(embeddedSource(1), compiledIdentity());
    CHECK(missOf(test.fixture.run(test.cache.lookup(key))) == MissReason::Absent);

    auto const sealed = test.cache.seal(contentsOf(1, 64));
    CHECK(sealed.view().key == key);
    auto const stored = test.fixture.run(test.cache.store(sealed));
    REQUIRE(stored.has_value());
    CHECK(*stored == StoreOutcome::Stored);

    auto const found = test.fixture.run(test.cache.lookup(key));
    auto const* const object = std::get_if<VerifiedObject>(&found);
    REQUIRE(object != nullptr);
    CHECK(object->view().source == sealed.view().source);
    CHECK(std::ranges::equal(object->view().payload, sealed.view().payload));
    CHECK(object->view().identity == compiledIdentity());
    auto const statistics = test.cache.statistics();
    CHECK(statistics.hits == 1);
    CHECK(statistics.misses == 1);
    CHECK(statistics.removedCorrupt == 0);
}

TEST_CASE("Cache.tornEntryIsAMissAndIsReplaced")
{
    auto test = CacheCase {};
    auto const sealed = test.cache.seal(contentsOf(2, 64));
    auto const key = sealed.view().key;
    auto torn = copyOf(sealed);
    torn.pop_back();
    auto const written = test.fixture.run(test.fixture.storage().write(key, std::move(torn)));
    REQUIRE(written.has_value());

    CHECK(missOf(test.fixture.run(test.cache.lookup(key))) == MissReason::Corrupt);
    CHECK_FALSE(test.holds(key));
    CHECK(test.cache.statistics().removedCorrupt == 1);

    REQUIRE(test.fixture.run(test.cache.store(sealed)).has_value());
    CHECK(hitsSource(test.fixture.run(test.cache.lookup(key)), sealed.view().source));
}

TEST_CASE("Cache.lyingLengthIsCorrupt")
{
    // A payload length that overflows the sum frames no size: torn, not tampered, though its MAC fails too.
    auto test = CacheCase {};
    auto const sealed = test.cache.seal(contentsOf(2, 64));
    auto const key = sealed.view().key;
    auto lying = copyOf(sealed);
    auto const& payloadLength = isoline::cache::rowOf(isoline::cache::EnvelopeField::PayloadLength);
    std::ranges::fill(std::span { lying }.subspan(payloadLength.offset, payloadLength.bytes),
                      std::byte { 0xFF });
    auto const written = test.fixture.run(test.fixture.storage().write(key, std::move(lying)));
    REQUIRE(written.has_value());

    CHECK(missOf(test.fixture.run(test.cache.lookup(key))) == MissReason::Corrupt);
    CHECK_FALSE(test.holds(key));
}

TEST_CASE("Cache.entryPastTheEntryCapIsCorrupt")
{
    // An entry larger than this cache stores is none of its own: read nothing of it. It stays: another
    // cache of the directory, with a larger cap, may have stored it.
    auto test = CacheCase { StorageKind::InMemory, CacheConfig { .maxEntryBytes = 1'024 } };
    auto const key = keyNumbered(7);
    REQUIRE(test.fixture.run(test.fixture.storage().write(key, std::vector<std::byte>(2'048))).has_value());
    CHECK(missOf(test.fixture.run(test.cache.lookup(key))) == MissReason::Corrupt);
    CHECK(test.holds(key));
    CHECK(test.cache.statistics().removedCorrupt == 0);
}

TEST_CASE("Cache.aSmallerCapDoesNotDestroyALargerCapsEntry")
{
    // Two caches of one key holder share one storage; the larger one's entry is past the smaller one's cap.
    auto wide = CacheCase {};
    auto const object = wide.cache.seal(contentsOf(1, 4'096));
    REQUIRE(wide.fixture.run(wide.cache.store(object)).has_value());
    auto const key = object.view().key;

    auto narrow = Cache { wide.fixture.storage(),
                          keyOf(1),
                          wide.clock,
                          CacheConfig { .maxEntryBytes = object.bytes().size() - 1 } };
    CHECK(missOf(wide.fixture.run(narrow.lookup(key))) == MissReason::Corrupt);
    CHECK(narrow.statistics().removedCorrupt == 0);
    CHECK(wide.holds(key));
    CHECK(hitsSource(wide.fixture.run(wide.cache.lookup(key)), embeddedSource(1)));
}

TEST_CASE("Cache.narrowerObjectLimitsDoNotDestroyAWiderCachesEntry")
{
    // The same, for the object limits an entry is verified under.
    auto wide = CacheCase {};
    auto const object = wide.cache.seal(contentsOf(1, 4'096));
    REQUIRE(wide.fixture.run(wide.cache.store(object)).has_value());
    auto const key = object.view().key;

    auto config = CacheConfig {};
    config.object.maxObjectBytes = 1'024;
    auto narrow = Cache { wide.fixture.storage(), keyOf(1), wide.clock, config };
    CHECK(missOf(wide.fixture.run(narrow.lookup(key))) == MissReason::Corrupt);
    CHECK(wide.holds(key));
}

TEST_CASE("Cache.entryShorterThanAnEnvelopeIsCorrupt")
{
    // Too short to frame any lengths: isTorn() names nothing, and the table's Truncated row says Corrupt.
    auto test = CacheCase {};
    auto const key = keyNumbered(8);
    REQUIRE(test.fixture.run(test.fixture.storage().write(key, std::vector<std::byte>(3))).has_value());
    CHECK(missOf(test.fixture.run(test.cache.lookup(key))) == MissReason::Corrupt);
    CHECK_FALSE(test.holds(key));
}

TEST_CASE("Cache.tamperedEntryIsAMiss")
{
    auto test = CacheCase {};
    auto const sealed = test.cache.seal(contentsOf(3, 64));
    auto const key = sealed.view().key;
    auto tampered = copyOf(sealed);
    tampered[tampered.size() - EnvelopeMacBytes - 1] ^= std::byte { 0x01 }; // The payload's last byte.
    auto const written = test.fixture.run(test.fixture.storage().write(key, std::move(tampered)));
    REQUIRE(written.has_value());

    CHECK(missOf(test.fixture.run(test.cache.lookup(key))) == MissReason::Tampered);
    CHECK(test.cache.statistics().removedCorrupt == 1);
    CHECK_FALSE(test.holds(key));
}

TEST_CASE("Cache.refusesAnEntryRenamedToAnotherKey")
{
    auto test = CacheCase {};
    auto const sealed = test.cache.seal(contentsOf(4, 64));
    auto const other = test.cache.keyFor(embeddedSource(5), compiledIdentity());
    REQUIRE(test.fixture.run(test.fixture.storage().write(other, copyOf(sealed))).has_value());

    CHECK(missOf(test.fixture.run(test.cache.lookup(other))) == MissReason::KeyMismatch);
    CHECK_FALSE(test.holds(other));
}

TEST_CASE("Cache.foreignKeyIsAMiss")
{
    auto test = CacheCase {};
    auto const foreign = isoline::cache::sealObject(keyOf(9), contentsOf(6, 64));
    auto const key = foreign.view().key;
    REQUIRE(test.fixture.run(test.fixture.storage().write(key, copyOf(foreign))).has_value());

    CHECK(missOf(test.fixture.run(test.cache.lookup(key))) == MissReason::ForeignKey);
    CHECK_FALSE(test.holds(key));
}

TEST_CASE("Cache.twoKeyHoldersShareADirectory")
{
    auto fixture = StorageFixture { StorageKind::Directory };
    auto const clock = core::platform::ManualWallClock {};
    auto first = Cache { fixture.storage(), keyOf(1), clock, CacheConfig {} };
    auto second = Cache { fixture.storage(), keyOf(2), clock, CacheConfig {} };
    auto const firstObject = first.seal(contentsOf(7, 64));
    auto const secondObject = second.seal(contentsOf(7, 64));
    REQUIRE(fixture.run(first.store(firstObject)).has_value());
    REQUIRE(fixture.run(second.store(secondObject)).has_value());

    auto const firstKey = first.keyFor(embeddedSource(7), compiledIdentity());
    auto const secondKey = second.keyFor(embeddedSource(7), compiledIdentity());
    CHECK(firstKey != secondKey);
    auto const scan = fixture.run(fixture.storage().scan(4));
    REQUIRE(scan.has_value());
    CHECK(scan->entryCount == 2);

    CHECK(hitsSource(fixture.run(first.lookup(firstKey)), embeddedSource(7)));
    CHECK(hitsSource(fixture.run(second.lookup(secondKey)), embeddedSource(7)));
    CHECK(first.statistics().removedCorrupt == 0);
    CHECK(second.statistics().removedCorrupt == 0);
    auto const after = fixture.run(fixture.storage().scan(4));
    REQUIRE(after.has_value());
    CHECK(after->entryCount == 2);
}

TEST_CASE("Cache.wrongBuildIsAMiss")
{
    auto test = CacheCase {};
    auto otherBuild = isoline::cache::buildIdentity();
    otherBuild.value[0] ^= std::byte { 0xFF };
    auto const object =
        isoline::cache::testing::sealObjectWithBuild(test.cache.key(), contentsOf(8, 64), otherBuild);
    auto const key = object.view().key;
    REQUIRE(test.fixture.run(test.fixture.storage().write(key, copyOf(object))).has_value());

    CHECK(missOf(test.fixture.run(test.cache.lookup(key))) == MissReason::WrongBuild);
    CHECK_FALSE(test.holds(key));
}

TEST_CASE("Cache.storageFailureIsAMiss")
{
    auto fixture = isoline::testing::MemoryFileSystemFixture {};
    auto storage = FailingStorage {};
    auto const clock = core::platform::ManualWallClock {};
    auto cache = Cache { storage, keyOf(1), clock, CacheConfig {} };
    auto const key = cache.keyFor(embeddedSource(1), compiledIdentity());
    CHECK(missOf(fixture.run(cache.lookup(key))) == MissReason::StorageFailed);

    auto const stored = fixture.run(cache.store(cache.seal(contentsOf(1, 64))));
    REQUIRE_FALSE(stored.has_value());
    CHECK(stored.error().code == StorageErrorCode::Io);
    auto const statistics = cache.statistics();
    CHECK(statistics.misses == 1);
    CHECK(statistics.storeFailures == 1);
    CHECK(statistics.removedCorrupt == 0);
}

TEST_CASE("Cache.storeMovesTheBufferOfAnObjectItConsumes")
{
    auto fixture = isoline::testing::MemoryFileSystemFixture {};
    auto storage = ScriptedStorage { fixture.clock(), Refusal::None };
    auto const clock = core::platform::ManualWallClock {};
    auto cache = Cache { storage, keyOf(1), clock, CacheConfig {} };
    auto const key = cache.keyFor(embeddedSource(1), compiledIdentity());

    // By reference the object stays whole, so its bytes are copied.
    auto kept = cache.seal(contentsOf(1, 64));
    auto const keptData = kept.bytes().data();
    REQUIRE(fixture.run(cache.store(kept)).has_value());
    CHECK(storage.lastWrite != keptData);
    CHECK_FALSE(kept.bytes().empty());

    // By rvalue the buffer itself reaches the storage, and the object is left empty.
    auto moved = cache.seal(contentsOf(1, 64));
    auto const movedData = moved.bytes().data();
    auto const movedSize = moved.bytes().size();
    auto const& after = moved; // read again below, once the object is moved-from
    auto const stored = fixture.run(cache.store(std::move(moved)));
    REQUIRE(stored.has_value());
    CHECK(*stored == StoreOutcome::Stored);
    CHECK(storage.lastWrite == movedData);
    CHECK(after.bytes().empty());
    CHECK(after.view().payload.empty());
    CHECK(hitsSource(fixture.run(cache.lookup(key)), embeddedSource(1)));
    CHECK(movedSize == kept.bytes().size());
}

TEST_CASE("Cache.releaseLeavesNoBytes")
{
    auto cache = CacheCase {};
    auto object = cache.cache.seal(contentsOf(1, 64));
    auto const size = object.bytes().size();
    auto const& after = object; // read again below, once the object is moved-from
    auto const released = std::move(object).release();
    CHECK(released.size() == size);
    CHECK(after.bytes().empty());
    CHECK(after.view().payload.empty());
}

TEST_CASE("Cache.countsTheHousekeepingThatFails")
{
    auto fixture = isoline::testing::MemoryFileSystemFixture {};
    auto storage = ScriptedStorage { fixture.clock(), Refusal::Housekeeping };
    auto const clock = core::platform::ManualWallClock {};
    auto cache = Cache { storage, keyOf(1), clock, CacheConfig {} };
    auto const key = cache.keyFor(embeddedSource(1), compiledIdentity());

    // The store is stored; its sweep and its scan failed, once each.
    auto const stored = fixture.run(cache.store(cache.seal(contentsOf(1, 64))));
    REQUIRE(stored.has_value());
    CHECK(*stored == StoreOutcome::Stored);
    CHECK(cache.statistics().failuresOf(HousekeepingStep::Sweep) == 1);
    CHECK(cache.statistics().failuresOf(HousekeepingStep::Scan) == 1);
    CHECK(cache.statistics().failuresOf(HousekeepingStep::Touch) == 0);

    // The hit is a hit; its touch failed.
    CHECK(hitsSource(fixture.run(cache.lookup(key)), embeddedSource(1)));
    auto const statistics = cache.statistics();
    CHECK(statistics.hits == 1);
    CHECK(statistics.failuresOf(HousekeepingStep::Touch) == 1);
    CHECK(statistics.failuresOf(HousekeepingStep::Sweep) == 1);
    CHECK(statistics.failuresOf(HousekeepingStep::Scan) == 1);
    CHECK(statistics.storeFailures == 0);
}

TEST_CASE("Cache.storeOfAnObjectPastTheCapKeepsItsBuffer")
{
    auto fixture = isoline::testing::MemoryFileSystemFixture {};
    auto storage = ScriptedStorage { fixture.clock(), Refusal::None };
    auto const clock = core::platform::ManualWallClock {};
    auto config = CacheConfig {};
    config.maxEntryBytes = 16;
    auto cache = Cache { storage, keyOf(1), clock, config };
    auto object = cache.seal(contentsOf(1, 64));
    auto const& after = object; // read again below: a skipped object is not consumed
    auto const stored = fixture.run(cache.store(std::move(object)));
    REQUIRE(stored.has_value());
    CHECK(*stored == StoreOutcome::SkippedTooLarge);
    CHECK_FALSE(after.bytes().empty());
    CHECK(storage.lastWrite == nullptr);
}

TEST_CASE("Cache.storageFailureLeavesTheEntry")
{
    // A read that fails judges no entry: nothing is removed.
    auto fixture = isoline::testing::MemoryFileSystemFixture {};
    auto storage = ScriptedStorage { fixture.clock(), Refusal::Reads };
    auto const clock = core::platform::ManualWallClock {};
    auto cache = Cache { storage, keyOf(1), clock, CacheConfig {} };
    auto const key = cache.keyFor(embeddedSource(1), compiledIdentity());
    CHECK(missOf(fixture.run(cache.lookup(key))) == MissReason::StorageFailed);
    CHECK(storage.removes == 0);
}

TEST_CASE("Cache.evictionStopsWhenNothingGoes")
{
    // Every entry held open by another program: the store is stored, eviction skips each, and a round that
    // removed nothing ends it rather than rescan the same entries.
    auto fixture = isoline::testing::MemoryFileSystemFixture {};
    auto storage = ScriptedStorage { fixture.clock(), Refusal::ContendedRemoves };
    auto const clock = core::platform::ManualWallClock {};
    auto cache =
        Cache { storage, keyOf(1), clock, CacheConfig { .maxTotalBytes = 1'024, .evictionBatch = 2 } };
    for (auto const ordinal: std::views::iota(std::uint32_t { 1 }, std::uint32_t { 4 }))
    {
        auto const stored = fixture.run(cache.store(cache.seal(contentsSealedTo(cache, ordinal, 1'024))));
        REQUIRE(stored.has_value());
        CHECK(*stored == StoreOutcome::Stored);
    }
    // The first store is at the cap (one scan); each later one scans once and removes nothing.
    CHECK(storage.scans == 3);
    CHECK(storage.removes == 2 + 2);
    CHECK(cache.statistics().evicted == 0);
}

TEST_CASE("Cache.oversizedEntryIsNotStored")
{
    auto test = CacheCase { StorageKind::InMemory, CacheConfig { .maxEntryBytes = 1'024 } };
    auto const object = test.cache.seal(contentsOf(1, 2'048));
    auto const stored = test.fixture.run(test.cache.store(object));
    REQUIRE(stored.has_value());
    CHECK(*stored == StoreOutcome::SkippedTooLarge);
    CHECK(missOf(test.fixture.run(test.cache.lookup(object.view().key))) == MissReason::Absent);
}

TEST_CASE("Cache.storesOnlyWhatItsObjectLimitsRead")
{
    // Narrower object limits than the default: sealing goes on, the store skips what lookup would refuse.
    auto config = CacheConfig {};
    config.object.maxObjectBytes = 1'024;
    auto test = CacheCase { StorageKind::InMemory, config };
    auto const object = test.cache.seal(contentsOf(1, 2'048));
    auto const stored = test.fixture.run(test.cache.store(object));
    REQUIRE(stored.has_value());
    CHECK(*stored == StoreOutcome::SkippedTooLarge);
    CHECK_FALSE(test.holds(object.view().key));
}

TEST_CASE("Cache.storeSkipsWhatEachObjectLimitRefuses")
{
    // One limit narrowed at a time below what the object needs: each alone makes the store skip it.
    auto const module = std::vector<std::byte>(256, std::byte { 0x11 });
    auto narrowIdentity = isoline::cache::ObjectLimits {};
    narrowIdentity.maxIdentityBytes = 1;
    auto narrowModule = isoline::cache::ObjectLimits {};
    narrowModule.maxModuleBytes = module.size() - 1;
    auto narrowObject = isoline::cache::ObjectLimits {};
    narrowObject.maxObjectBytes = module.size();
    for (auto const& limits: { narrowIdentity, narrowModule, narrowObject })
    {
        auto config = CacheConfig {};
        config.object = limits;
        auto test = CacheCase { StorageKind::InMemory, config };
        auto const object = test.cache.seal(ObjectContents {
            .source = isoline::cache::CoreModuleSource { .moduleHash = isoline::cache::hashModule(module) },
            .identity = compiledIdentity(),
            .moduleBytes = module,
            .payload = std::vector<std::byte>(16, std::byte { 0x5A }),
        });
        auto const stored = test.fixture.run(test.cache.store(object));
        REQUIRE(stored.has_value());
        CHECK(*stored == StoreOutcome::SkippedTooLarge);
        CHECK_FALSE(test.holds(object.view().key));
    }
}

TEST_CASE("Cache.canSealWhatSomeReaderWouldAccept")
{
    // Sealing what no reader accepts is a contract violation, so a caller with outside contents asks first:
    // the default limits or the configured ones, whichever is wider, decide.
    auto const small = contentsOf(1, 16);
    auto const tooLarge = ObjectContents {
        .source = small.source,
        .identity = small.identity,
        .moduleBytes = small.moduleBytes,
        .payload = std::vector<std::byte>(isoline::cache::ObjectLimits {}.maxObjectBytes, std::byte { 0x5A }),
    };
    auto narrow = CacheConfig {};
    narrow.object.maxObjectBytes = 1'024;
    auto wide = CacheConfig {};
    wide.object.maxObjectBytes = isoline::cache::ObjectLimits {}.maxObjectBytes + 4'096;
    SECTION("the default limits")
    {
        auto const test = CacheCase { StorageKind::InMemory, CacheConfig {} };
        CHECK(test.cache.canSeal(small));
        CHECK_FALSE(test.cache.canSeal(tooLarge));
    }
    SECTION("narrower configured limits leave the default ones in force")
    {
        auto const test = CacheCase { StorageKind::InMemory, narrow };
        CHECK(test.cache.canSeal(contentsOf(1, 2'048)));
        CHECK_FALSE(test.cache.canSeal(tooLarge));
    }
    SECTION("wider configured limits widen it")
    {
        auto const test = CacheCase { StorageKind::InMemory, wide };
        CHECK(test.cache.canSeal(tooLarge));
    }
}

TEST_CASE("Cache.sealsAndFindsWhatOnlyItsWiderLimitsAccept", "[.large]")
{
    // Hidden: hashing 64 MiB five times takes a minute under ASan; run it by its tag.
    // A module past the default cap, in a cache configured to take it: sealed (no contract violation),
    // stored, and found again.
    auto config = CacheConfig {};
    config.maxEntryBytes = std::uint64_t { 128 } << 20U;
    config.object.maxModuleBytes = std::uint64_t { 128 } << 20U;
    auto test = CacheCase { StorageKind::InMemory, config };
    auto const module =
        std::vector<std::byte>(isoline::cache::ObjectLimits {}.maxModuleBytes + 1, std::byte { 0x11 });
    auto const source = CoreModuleSource { .moduleHash = isoline::cache::hashModule(module) };
    auto const object = test.cache.seal(ObjectContents {
        .source = source, .identity = compiledIdentity(), .moduleBytes = module, .payload = {} });
    auto const stored = test.fixture.run(test.cache.store(object));
    REQUIRE(stored.has_value());
    CHECK(*stored == StoreOutcome::Stored);
    CHECK(hitsSource(test.fixture.run(test.cache.lookup(object.view().key)),
                     isoline::cache::ModuleSource { source }));
}

TEST_CASE("Cache.evictsLeastRecentlyUsed")
{
    constexpr auto EntryBytes = std::size_t { 3 } << 10U;
    auto test =
        CacheCase { StorageKind::InMemory, CacheConfig { .maxTotalBytes = std::uint64_t { 10 } << 10U } };
    auto keys = std::vector<CacheKey> {};
    for (auto const ordinal: std::views::iota(std::uint32_t { 1 }, std::uint32_t { 4 }))
    {
        test.fixture.setTime(ordinal);
        auto const object = test.cache.seal(contentsSealedTo(test.cache, ordinal, EntryBytes));
        REQUIRE(object.bytes().size() == EntryBytes);
        auto const stored = test.fixture.run(test.cache.store(object));
        REQUIRE(stored.has_value());
        keys.push_back(object.view().key);
    }
    test.fixture.setTime(4);
    REQUIRE(hitsSource(test.fixture.run(test.cache.lookup(keys[0])), embeddedSource(1)));

    test.fixture.setTime(5);
    auto const fourth = test.cache.seal(contentsSealedTo(test.cache, 4, EntryBytes));
    REQUIRE(test.fixture.run(test.cache.store(fourth)).has_value());

    CHECK(test.holds(keys[0]));
    CHECK_FALSE(test.holds(keys[1]));
    CHECK(test.holds(keys[2]));
    CHECK(test.holds(fourth.view().key));
    CHECK(test.totalBytes() <= std::uint64_t { 9 } << 10U);
    CHECK(test.cache.statistics().evicted == 1);
}

TEST_CASE("Cache.evictsNothingUpToTheCap")
{
    // At the cap exactly nothing goes: eviction starts past maxTotalBytes, not past its target.
    constexpr auto EntryBytes = std::size_t { 1 } << 10U;
    auto test =
        CacheCase { StorageKind::InMemory, CacheConfig { .maxTotalBytes = std::uint64_t { 2 } << 10U } };
    for (auto const ordinal: std::views::iota(std::uint32_t { 1 }, std::uint32_t { 3 }))
    {
        test.fixture.setTime(ordinal);
        REQUIRE(test.fixture
                    .run(test.cache.store(test.cache.seal(contentsSealedTo(test.cache, ordinal, EntryBytes))))
                    .has_value());
    }
    CHECK(test.totalBytes() == 2 * EntryBytes);
    CHECK(test.cache.statistics().evicted == 0);
}

TEST_CASE("Cache.evictionStopsAtTheTargetExactly")
{
    // Nine entries are exactly 90 % of the cap: a batch of three oldest yields two removals, not three.
    constexpr auto EntryBytes = std::size_t { 1 } << 10U;
    constexpr auto MaxTotal = std::uint64_t { 10 } << 10U;
    auto test =
        CacheCase { StorageKind::InMemory, CacheConfig { .maxTotalBytes = MaxTotal, .evictionBatch = 3 } };
    for (auto const number: std::views::iota(1, 11))
    {
        test.fixture.setTime(number);
        REQUIRE(test.fixture
                    .run(test.fixture.storage().write(keyNumbered(static_cast<std::uint8_t>(number)),
                                                      std::vector<std::byte>(EntryBytes)))
                    .has_value());
    }
    test.fixture.setTime(11);
    auto const object = test.cache.seal(contentsSealedTo(test.cache, 1, EntryBytes));
    REQUIRE(test.fixture.run(test.cache.store(object)).has_value());

    CHECK(test.totalBytes() == MaxTotal / 10 * 9);
    CHECK(test.cache.statistics().evicted == 2);
}

TEST_CASE("Cache.evictionSeesPastTheBatch")
{
    // Ten entries over a cap of five, and a scan that keeps the two oldest: one store's eviction rescans
    // until the total is at most 90 % of the cap.
    constexpr auto EntryBytes = std::size_t { 1 } << 10U;
    constexpr auto MaxTotal = std::uint64_t { 5 } << 10U;
    auto test =
        CacheCase { StorageKind::InMemory, CacheConfig { .maxTotalBytes = MaxTotal, .evictionBatch = 2 } };
    for (auto const number: std::views::iota(1, 11))
    {
        test.fixture.setTime(number);
        REQUIRE(test.fixture
                    .run(test.fixture.storage().write(keyNumbered(static_cast<std::uint8_t>(number)),
                                                      std::vector<std::byte>(EntryBytes)))
                    .has_value());
    }
    test.fixture.setTime(11);
    auto const object = test.cache.seal(contentsSealedTo(test.cache, 1, EntryBytes));
    REQUIRE(test.fixture.run(test.cache.store(object)).has_value());

    CHECK(test.totalBytes() <= MaxTotal / 10 * 9);
    CHECK(test.cache.statistics().evicted == 7);
    CHECK(test.holds(object.view().key));
}

TEST_CASE("Cache.removesStaleTemporaries")
{
    // A store sweeps what dead writers left: a temporary older than staleTemporaryAge by the cache's clock.
    auto test = CacheCase { StorageKind::Directory };
    auto const temporary = std::string { "user/isoline/tmp/" } + std::string(32, 'a') + ".partial";
    test.fixture.fileSystem().model().addFile(temporary, "died at t=0");
    // One written a minute before the store is a live writer's: it is not stale, and stays.
    test.fixture.fileSystem().clock().setNow(
        std::chrono::system_clock::time_point { std::chrono::seconds { 7'140 } });
    auto const live = std::string { "user/isoline/tmp/" } + std::string(32, 'b') + ".partial";
    test.fixture.fileSystem().model().addFile(live, "writing at t=7140");
    test.clock.setNow(std::chrono::system_clock::time_point { std::chrono::hours { 2 } });
    REQUIRE(test.fixture.run(test.cache.store(test.cache.seal(contentsOf(1, 64)))).has_value());
    // The sweep found the stale one already, and left the live one: one is left for a sweep of everything.
    auto const left = test.fixture.run(test.fixture.storage().removeTemporariesOlderThan(
        core::fs::FileTime { .seconds = std::int64_t { 1 } << 40U, .nanoseconds = 0 }));
    REQUIRE(left.has_value());
    CHECK(*left == 1);
}

TEST_CASE("Cache.oneCacheServesLookupStoreAndEvictFromManyThreads", "[threading]")
{
    // One Cache, over one storage, used from several threads at once: each stores and looks up four keys,
    // and a cap of three entries keeps eviction running throughout. Every lookup is counted once.
    constexpr auto Threads = 6;
    constexpr auto Rounds = 24;
    auto const clock = core::platform::ManualWallClock {};
    auto storage = isoline::cache::InMemoryCacheStorage { clock };
    auto const sample = Cache { storage, keyOf(1), clock, CacheConfig {} }.seal(contentsOf(1, 512));
    auto const entryBytes = sample.bytes().size();
    auto cache = Cache { storage, keyOf(1), clock, CacheConfig { .maxTotalBytes = entryBytes * 3 } };
    auto ready = std::atomic<int> { 0 };
    auto const work = [&] {
        auto fixture = isoline::testing::MemoryFileSystemFixture {};
        ready.fetch_add(1);
        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds { 30 };
        while (ready.load() < Threads && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        for (auto const round: std::views::iota(0, Rounds))
        {
            auto const ordinal = static_cast<std::uint32_t>(round % 4) + 1;
            auto const object = cache.seal(contentsOf(ordinal, 512));
            std::ignore = fixture.run(cache.store(object));
            std::ignore = fixture.run(cache.lookup(object.view().key));
            std::ignore = fixture.run(cache.lookup(cache.keyFor(embeddedSource(9), compiledIdentity())));
        }
    };
    {
        auto threads = std::vector<std::thread> {};
        for ([[maybe_unused]] auto const index: std::views::iota(0, Threads))
            threads.emplace_back(work);
        for (auto& thread: threads)
            thread.join();
    }
    auto const statistics = cache.statistics();
    CHECK(statistics.hits + statistics.misses == std::uint64_t { 2 } * Threads * Rounds);
    CHECK(statistics.misses >= std::uint64_t { Threads } * Rounds); // the key nobody stored
    CHECK(statistics.storeFailures == 0);
    CHECK(statistics.evicted > 0);
    auto fixture = isoline::testing::MemoryFileSystemFixture {};
    auto const scan = fixture.run(storage.scan(8));
    REQUIRE(scan.has_value());
    CHECK(scan->totalBytes <= entryBytes * 3);
}

TEST_CASE("Cache.concurrentStoresOfOneKey", "[threading]")
{
    // Eight caches, each with storage and descriptors of its own on a thread of its own, store one object
    // at once, as eight processes compiling one module do: every store stored, one entry, no temporary.
    constexpr auto Stores = 8;
    auto const directory = core::testing::ScopedTempDir { "isoline-cache" };
    auto ready = std::atomic<int> { 0 };
    auto stored = std::atomic<int> { 0 };
    // Made here, on the test's own thread: keyOf() asserts, and Catch2 allows one thread to assert at a time.
    auto keys = std::vector<MacKey> {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, Stores))
        keys.push_back(keyOf(1));
    auto const storeOnce = [&](std::uint8_t seed, MacKey key) {
        auto fixture = NativeFileSystemFixture {};
        auto base = fixture.open(directory.path());
        auto random = CountingRandom { seed };
        auto opened = fixture.run(DirectoryCacheStorage::open(*base, { "isoline" }, random, fixture.clock()));
        ready.fetch_add(1);
        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds { 30 };
        while (ready.load() < Stores && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        if (!opened)
            return;
        auto cache = Cache { **opened, std::move(key), fixture.clock(), CacheConfig {} };
        auto const result = fixture.run(cache.store(cache.seal(contentsOf(1, 4'096))));
        auto const refusedReplacement = !result && !isoline::cache::testing::renameReplacesAnOpenFile()
                                        && result.error().code == StorageErrorCode::Contended;
        if ((result && *result == StoreOutcome::Stored) || refusedReplacement)
            stored.fetch_add(1);
    };
    {
        auto threads = std::vector<std::thread> {};
        for (auto const index: std::views::iota(0, Stores))
            threads.emplace_back(storeOnce,
                                 static_cast<std::uint8_t>((0x10 * index) + 1),
                                 std::move(keys[static_cast<std::size_t>(index)]));
        for (auto& thread: threads)
            thread.join();
    }
    CHECK(stored.load() == Stores);

    auto fixture = NativeFileSystemFixture {};
    auto base = fixture.open(directory.path());
    auto random = CountingRandom { 0xF1 };
    auto opened = fixture.run(DirectoryCacheStorage::open(*base, { "isoline" }, random, fixture.clock()));
    REQUIRE(opened.has_value());
    auto const scan = fixture.run((*opened)->scan(4));
    REQUIRE(scan.has_value());
    CHECK(scan->entryCount == 1);
    CHECK(std::filesystem::is_empty(directory.path() / "isoline" / "tmp"));
    auto cache = Cache { **opened, keyOf(1), fixture.clock(), CacheConfig {} };
    CHECK(hitsSource(fixture.run(cache.lookup(cache.keyFor(embeddedSource(1), compiledIdentity()))),
                     embeddedSource(1)));
}
