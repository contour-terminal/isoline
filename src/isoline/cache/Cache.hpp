// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file
/// The ahead-of-time cache (D11, D12): finds a verified object by its key, stores sealed ones, and keeps the
/// storage under its size by evicting the least recently used entries. Every entry is attacker-controlled
/// until its MAC verifies; a defective one is a miss with a reason, and is removed.

#include <core/async/Task.hpp>
#include <core/platform/Clock.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <variant>
#include <vector>

#include <isoline/api/EngineIdentity.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/CacheStorage.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/MacKey.hpp>

namespace isoline::cache
{

/// What a Cache is constructed with: its size, the caps it reads entries with, and how it evicts.
struct CacheConfig
{
    std::uint64_t maxTotalBytes = std::uint64_t { 256 } << 20; ///< The entries' total past which it evicts.
    std::uint64_t maxEntryBytes = std::uint64_t { 64 } << 20;  ///< The largest entry it stores or reads.
    std::uint32_t evictionBatch = 4'096;                       ///< How many of the oldest one scan keeps.
    std::uint32_t maxEvictionRounds = 8;                       ///< How many scans one eviction makes at most.
    std::chrono::seconds staleTemporaryAge {
        3'600
    }; ///< The age past which a temporary was left by a dead writer.
    ObjectLimits object {}; ///< The caps an entry is verified under.
};

/// How far below maxTotalBytes eviction brings the entries' total, in percent of it (D12).
inline constexpr auto EvictionTargetPercent = std::uint64_t { 90 };

/// Why a lookup found no usable entry. Every reason but Absent and StorageFailed is one of the entry's, and
/// removes it, except an entry past this cache's own caps: another cache's wider ones stored it, so it stays.
enum class MissReason : std::uint8_t
{
    Absent,        ///< There is no entry of the key.
    Corrupt,       ///< It is torn, truncated, too large or malformed.
    Tampered,      ///< Its MAC does not verify.
    ForeignKey,    ///< Another key holder sealed it.
    KeyMismatch,   ///< It verifies, but is sealed under another cache key: renamed.
    WrongBuild,    ///< It verifies, but another build compiled it.
    StorageFailed, ///< The storage could not be read; the entry, if any, stays.
};

/// What a miss does with the entry it found.
enum class EntryDisposition : std::uint8_t
{
    Keep,   ///< Nothing: there is none, it could not be judged, or another cache may have stored it.
    Remove, ///< It is defective: removed, so that the next store replaces it.
};

/// A lookup that found no usable entry.
struct Miss
{
    MissReason reason; ///< Why.
};

/// What a lookup found: the verified object, or why there is none.
using LookupResult = std::variant<VerifiedObject, Miss>;

/// What a store did with an object.
enum class StoreOutcome : std::uint8_t
{
    Stored,          ///< It is the entry of its key now.
    SkippedTooLarge, ///< It is larger than the cache's caps, so not stored; it still runs.
};

/// A step of a Cache's housekeeping, which a failure of leaves the operation it serves done.
enum class HousekeepingStep : std::uint8_t
{
    Touch, ///< A hit's touch: the entry keeps its place in the eviction order.
    Sweep, ///< The sweep of stale temporaries: the next store's sweep retries it.
    Scan,  ///< The scan eviction starts from: the entries are not evicted this time.
};

/// The number of HousekeepingStep enumerators.
inline constexpr auto HousekeepingStepCount = std::size_t { 3 };

/// What a Cache has done since it was constructed.
struct CacheStatistics
{
    std::uint64_t hits;           ///< Lookups that found a verified object.
    std::uint64_t misses;         ///< Lookups that found none, for any reason.
    std::uint64_t removedCorrupt; ///< Defective entries a lookup removed.
    std::uint64_t evicted;        ///< Entries eviction removed.
    std::uint64_t storeFailures;  ///< Stores the storage refused.
    /// Failures of each HousekeepingStep, at its index; a storage whose scans always fail never evicts.
    std::array<std::uint64_t, HousekeepingStepCount> housekeepingFailures;

    /// @param step A housekeeping step.
    /// @return How many times it failed.
    [[nodiscard]] constexpr std::uint64_t failuresOf(HousekeepingStep step) const noexcept
    {
        return housekeepingFailures[static_cast<std::size_t>(step)];
    }
};

/// One key holder's view of one storage. Any number of coroutines, on any threads, may use one Cache at once:
/// its configuration is fixed at construction and its statistics are atomics.
class Cache
{
  public:
    /// @param storage Where the entries are; borrowed, it outlives the cache.
    /// @param key The key holder's key, which seals and verifies every entry.
    /// @param clock Where the time stale temporaries are judged by comes from; borrowed.
    /// @param config The cache's caps and eviction.
    Cache(ICacheStorage& storage, MacKey key, core::platform::IWallClock const& clock, CacheConfig config);

    /// deriveKey() with this cache's key id and this build's identity.
    /// @param source The module the code is compiled from.
    /// @param identity The identity of the engine it is compiled for.
    /// @return The key of its entry.
    [[nodiscard]] CacheKey keyFor(ModuleSource const& source, api::EngineIdentity const& identity) const;

    /// Reads the entry @p key (at most maxEntryBytes), verifies it, and checks that it is sealed under
    /// @p key and by this build; a hit touches it. Never fails: a storage error is Miss{StorageFailed}, and
    /// every other miss but Absent removes the entry.
    /// @param key The entry's key, from keyFor().
    /// @return The verified object, or why there is none.
    [[nodiscard]] core::async::Task<LookupResult> lookup(CacheKey key);

    /// Seals @p contents under this cache's key and build. Pure: no I/O. Contents that neither the default
    /// ObjectLimits nor the configured ones accept are a contract violation; ones only the configured
    /// limits refuse are sealed, and store() skips them.
    /// @param contents What to seal.
    /// @return The object.
    [[nodiscard]] VerifiedObject seal(ObjectContents contents) const;

    /// Whether seal() accepts @p contents: some reader, the default limits' or the configured ones', would
    /// accept the object. A caller whose contents come from outside asks first, since sealing what no
    /// reader accepts is a contract violation. Pure. It judges what fitsWithin() does: that @p contents'
    /// source matches its module bytes is a separate precondition of seal(), which the caller keeps by
    /// deriving the source from those bytes.
    /// @param contents What would be sealed.
    /// @return Whether seal() may be called with it.
    [[nodiscard]] bool canSeal(ObjectContents const& contents) const;

    /// Stores @p object under its key, unless it is larger than the cache reads (SkippedTooLarge), then
    /// removes stale temporaries and evicts (D12). Eviction's own failures leave the store stored.
    /// StorageErrorCode::Contended (another program holds the entry open) is not stored, and the present
    /// entry stays.
    /// @param object An object of this cache's seal().
    /// @return What was done, or why the storage refused it.
    [[nodiscard]] core::async::Task<std::expected<StoreOutcome, StorageError>> store(
        VerifiedObject const& object);

    /// As store(VerifiedObject const&), but takes @p object's buffer into the storage without copying it:
    /// the buffer of a 64 MiB module is not allocated twice. @p object is consumed when store() is called,
    /// whether or not the write then succeeds: a caller that would retry a failed store seals again. One that
    /// is skipped (SkippedTooLarge) is left as it was.
    /// @param object An object of this cache's seal().
    /// @return What was done, or why the storage refused it.
    [[nodiscard]] core::async::Task<std::expected<StoreOutcome, StorageError>> store(VerifiedObject&& object);

    /// @return The key holder's key.
    [[nodiscard]] MacKey const& key() const noexcept;

    /// @return What the cache has done so far.
    [[nodiscard]] CacheStatistics statistics() const noexcept;

  private:
    /// @return The limits seal() and canSeal() both apply: the larger of the defaults and the configured ones
    ///         in every field, which is what some reader would accept.
    [[nodiscard]] ObjectLimits sealLimits() const noexcept;

    /// @param object An object about to be stored.
    /// @return Whether it is within the entry cap and the configured object limits: what lookup() reads.
    [[nodiscard]] bool isReadable(VerifiedObject const& object) const;

    /// What store() runs: writes @p bytes as the entry @p key, then evicts.
    /// @param key The entry's key.
    /// @param bytes The object's bytes; nullopt for one past the cache's caps, which is not stored.
    /// @return What was done, or why the storage refused it.
    [[nodiscard]] core::async::Task<std::expected<StoreOutcome, StorageError>> storeEntry(
        CacheKey key, std::optional<std::vector<std::byte>> bytes);

    /// Counts one failure of @p step.
    /// @param step The housekeeping step that failed.
    void countFailure(HousekeepingStep step) noexcept;

    /// Counts a miss of the entry @p key, and removes the entry where @p disposition says so.
    /// @param key The entry's key.
    /// @param reason Why it is a miss.
    /// @param disposition What becomes of the entry.
    /// @return The miss.
    [[nodiscard]] core::async::Task<LookupResult> missed(CacheKey key,
                                                         MissReason reason,
                                                         EntryDisposition disposition);

    /// Removes temporaries older than staleTemporaryAge, then the least recently used entries until their
    /// total is at most EvictionTargetPercent of maxTotalBytes, if it exceeds maxTotalBytes.
    [[nodiscard]] core::async::Task<void> evict();

    ICacheStorage& _storage;                        ///< Where the entries are.
    MacKey _key;                                    ///< The key holder's key.
    core::platform::IWallClock const& _clock;       ///< What stale temporaries are judged by.
    CacheConfig _config;                            ///< Caps and eviction.
    std::atomic<std::uint64_t> _hits = 0;           ///< CacheStatistics::hits.
    std::atomic<std::uint64_t> _misses = 0;         ///< CacheStatistics::misses.
    std::atomic<std::uint64_t> _removedCorrupt = 0; ///< CacheStatistics::removedCorrupt.
    std::atomic<std::uint64_t> _evicted = 0;        ///< CacheStatistics::evicted.
    std::atomic<std::uint64_t> _storeFailures = 0;  ///< CacheStatistics::storeFailures.
    /// CacheStatistics::housekeepingFailures.
    std::array<std::atomic<std::uint64_t>, HousekeepingStepCount> _housekeepingFailures {};
};

} // namespace isoline::cache
