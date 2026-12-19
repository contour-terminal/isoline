// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/Cache.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/cache/BuildIdentity.hpp>
#include <isoline/cache/ObjectError.hpp>
#include <isoline/cache/detail/FileTime.hpp>

namespace isoline::cache
{

namespace
{
    /// One miss reason, and what it does with the entry.
    struct MissReasonRow
    {
        MissReason reason;            ///< The reason; equal to the row's index.
        EntryDisposition disposition; ///< What becomes of the entry.
    };

    /// Every miss reason, in MissReason order.
    constexpr auto MissReasons = std::to_array<MissReasonRow>({
        { .reason = MissReason::Absent, .disposition = EntryDisposition::Keep },
        { .reason = MissReason::Corrupt, .disposition = EntryDisposition::Remove },
        { .reason = MissReason::Tampered, .disposition = EntryDisposition::Remove },
        { .reason = MissReason::ForeignKey, .disposition = EntryDisposition::Remove },
        { .reason = MissReason::KeyMismatch, .disposition = EntryDisposition::Remove },
        { .reason = MissReason::WrongBuild, .disposition = EntryDisposition::Remove },
        { .reason = MissReason::StorageFailed, .disposition = EntryDisposition::Keep },
    });

    static_assert(MissReasons.size()
                          == static_cast<std::size_t>(std::to_underlying(MissReason::StorageFailed)) + 1
                      && std::ranges::all_of(std::views::iota(std::size_t { 0 }, MissReasons.size()),
                                             [](std::size_t index) {
                                                 return static_cast<std::size_t>(
                                                            std::to_underlying(MissReasons[index].reason))
                                                        == index;
                                             }),
                  "MissReasons must hold one row per MissReason, at the index of its enumerator");

    /// One object error, and the miss it is.
    struct ObjectErrorRow
    {
        ObjectError error;            ///< The error; equal to the row's index.
        MissReason reason;            ///< The miss it is.
        EntryDisposition disposition; ///< What becomes of the entry.
    };

    /// Every object error, in ObjectError order: a MAC that does not verify is tampering, another key
    /// holder's object is foreign, and every structural defect is corruption (as is a MAC that fails on an
    /// entry that isTorn(), which lookup() decides before this table). An entry past the configured limits
    /// stays: another cache of the directory, with wider limits, stored it.
    constexpr auto ObjectErrorMisses = std::to_array<ObjectErrorRow>({
        { .error = ObjectError::TooLarge,
          .reason = MissReason::Corrupt,
          .disposition = EntryDisposition::Keep },
        { .error = ObjectError::Truncated,
          .reason = MissReason::Corrupt,
          .disposition = EntryDisposition::Remove },
        { .error = ObjectError::BadMagic,
          .reason = MissReason::Corrupt,
          .disposition = EntryDisposition::Remove },
        { .error = ObjectError::UnsupportedFormatVersion,
          .reason = MissReason::Corrupt,
          .disposition = EntryDisposition::Remove },
        { .error = ObjectError::ForeignKey,
          .reason = MissReason::ForeignKey,
          .disposition = EntryDisposition::Remove },
        { .error = ObjectError::MacMismatch,
          .reason = MissReason::Tampered,
          .disposition = EntryDisposition::Remove },
        { .error = ObjectError::NonZeroReserved,
          .reason = MissReason::Corrupt,
          .disposition = EntryDisposition::Remove },
        { .error = ObjectError::LengthMismatch,
          .reason = MissReason::Corrupt,
          .disposition = EntryDisposition::Remove },
        { .error = ObjectError::BadSource,
          .reason = MissReason::Corrupt,
          .disposition = EntryDisposition::Remove },
        { .error = ObjectError::BadIdentity,
          .reason = MissReason::Corrupt,
          .disposition = EntryDisposition::Remove },
        { .error = ObjectError::ModuleHashMismatch,
          .reason = MissReason::Corrupt,
          .disposition = EntryDisposition::Remove },
    });

    static_assert(ObjectErrorMisses.size()
                          == static_cast<std::size_t>(std::to_underlying(LastObjectError)) + 1
                      && std::ranges::all_of(std::views::iota(std::size_t { 0 }, ObjectErrorMisses.size()),
                                             [](std::size_t index) {
                                                 return static_cast<std::size_t>(std::to_underlying(
                                                            ObjectErrorMisses[index].error))
                                                        == index;
                                             }),
                  "ObjectErrorMisses must hold one row per ObjectError, at the index of its enumerator");

    /// One storage error, and the miss it is.
    struct StorageErrorMissRow
    {
        StorageErrorCode code;        ///< The error; equal to the row's index.
        MissReason reason;            ///< The miss it is.
        EntryDisposition disposition; ///< What becomes of the entry.
    };

    /// Every storage error, in StorageErrorCode order: a failure of the storage judges no entry, so it
    /// stays. A read past the cap is corruption to this cache, but the entry stays too: another cache of
    /// the directory, with a larger cap, stored it, and eviction reclaims its space.
    constexpr auto StorageErrorMisses = std::to_array<StorageErrorMissRow>({
        { .code = StorageErrorCode::Unavailable,
          .reason = MissReason::StorageFailed,
          .disposition = EntryDisposition::Keep },
        { .code = StorageErrorCode::TooLarge,
          .reason = MissReason::Corrupt,
          .disposition = EntryDisposition::Keep },
        { .code = StorageErrorCode::Io,
          .reason = MissReason::StorageFailed,
          .disposition = EntryDisposition::Keep },
        { .code = StorageErrorCode::Exposed,
          .reason = MissReason::StorageFailed,
          .disposition = EntryDisposition::Keep },
        { .code = StorageErrorCode::ForeignOwner,
          .reason = MissReason::StorageFailed,
          .disposition = EntryDisposition::Keep },
        { .code = StorageErrorCode::AccessUnknown,
          .reason = MissReason::StorageFailed,
          .disposition = EntryDisposition::Keep },
        { .code = StorageErrorCode::NotADirectory,
          .reason = MissReason::StorageFailed,
          .disposition = EntryDisposition::Keep },
        { .code = StorageErrorCode::Contended,
          .reason = MissReason::StorageFailed,
          .disposition = EntryDisposition::Keep },
    });

    static_assert(
        StorageErrorMisses.size() == static_cast<std::size_t>(std::to_underlying(LastStorageErrorCode)) + 1
            && std::ranges::all_of(std::views::iota(std::size_t { 0 }, StorageErrorMisses.size()),
                                   [](std::size_t index) {
                                       return static_cast<std::size_t>(
                                                  std::to_underlying(StorageErrorMisses[index].code))
                                              == index;
                                   }),
        "StorageErrorMisses must hold one row per StorageErrorCode, at the index of its enumerator");

    /// @return What a miss for @p reason does with the entry.
    [[nodiscard]] constexpr EntryDisposition dispositionOf(MissReason reason) noexcept
    {
        return MissReasons[static_cast<std::size_t>(reason)].disposition;
    }

    /// @return The larger of each cap of @p first and @p second.
    [[nodiscard]] constexpr ObjectLimits widestOf(ObjectLimits const& first,
                                                  ObjectLimits const& second) noexcept
    {
        return ObjectLimits {
            .maxObjectBytes = std::max(first.maxObjectBytes, second.maxObjectBytes),
            .maxIdentityBytes = std::max(first.maxIdentityBytes, second.maxIdentityBytes),
            .maxModuleBytes = std::max(first.maxModuleBytes, second.maxModuleBytes),
        };
    }

    /// @return EvictionTargetPercent of @p maxTotalBytes, without overflow.
    [[nodiscard]] constexpr std::uint64_t evictionTargetOf(std::uint64_t maxTotalBytes) noexcept
    {
        return (maxTotalBytes / 100 * EvictionTargetPercent)
               + (maxTotalBytes % 100 * EvictionTargetPercent / 100);
    }
} // namespace

Cache::Cache(ICacheStorage& storage, MacKey key, core::platform::IWallClock const& clock, CacheConfig config):
    _storage { storage }, _key { std::move(key) }, _clock { clock }, _config { config }
{
}

CacheKey Cache::keyFor(ModuleSource const& source, api::EngineIdentity const& identity) const
{
    return deriveKey(_key.id(), source, buildIdentity(), identity);
}

core::async::Task<LookupResult> Cache::lookup(CacheKey key)
{
    auto read = co_await _storage.read(key, _config.maxEntryBytes);
    if (!read)
    {
        auto const& row = StorageErrorMisses[static_cast<std::size_t>(read.error().code)];
        co_return co_await missed(key, row.reason, row.disposition);
    }
    if (!read->has_value())
        co_return co_await missed(key, MissReason::Absent, dispositionOf(MissReason::Absent));

    // A torn entry fails its MAC as tampering does; its header, read before the bytes move, tells them apart.
    auto const torn = isTorn(**read);
    auto verified = verifyObject(_key, std::move(**read), _config.object);
    auto reason = std::optional<MissReason> {};
    auto disposition = EntryDisposition::Keep;
    if (!verified)
    {
        auto const& row = ObjectErrorMisses[static_cast<std::size_t>(verified.error())];
        reason = row.reason;
        disposition = row.disposition;
        if (verified.error() == ObjectError::MacMismatch && torn)
        {
            reason = MissReason::Corrupt;
            disposition = dispositionOf(MissReason::Corrupt);
        }
    }
    // The MAC binds the object to this key holder; these bind it to this name and this build (D11).
    else if (verified->view().key != key)
    {
        reason = MissReason::KeyMismatch;
        disposition = dispositionOf(MissReason::KeyMismatch);
    }
    else if (verified->view().build != buildIdentity())
    {
        reason = MissReason::WrongBuild;
        disposition = dispositionOf(MissReason::WrongBuild);
    }
    if (reason)
        co_return co_await missed(key, *reason, disposition);

    // A touch that fails costs only the entry's place in the eviction order.
    if (auto const touched = co_await _storage.touch(key); !touched)
        countFailure(HousekeepingStep::Touch);
    _hits.fetch_add(1, std::memory_order_relaxed);
    co_return LookupResult { std::move(*verified) };
}

VerifiedObject Cache::seal(ObjectContents contents) const
{
    // Sealing is refused only for what no reader could accept; what the configured limits alone refuse,
    // store() skips as too large rather than end the process.
    return sealObject(_key, std::move(contents), sealLimits());
}

bool Cache::canSeal(ObjectContents const& contents) const
{
    return fitsWithin(contents, sealLimits());
}

ObjectLimits Cache::sealLimits() const noexcept
{
    return widestOf(ObjectLimits {}, _config.object);
}

bool Cache::isReadable(VerifiedObject const& object) const
{
    return object.bytes().size() <= _config.maxEntryBytes && fitsWithin(object, _config.object);
}

core::async::Task<std::expected<StoreOutcome, StorageError>> Cache::store(VerifiedObject const& object)
{
    // Only what lookup() reads back is stored: within the entry cap and the configured object limits. The
    // bytes are copied here, before the task starts, so that it holds no reference to the caller's object.
    if (!isReadable(object))
        return storeEntry(object.view().key, std::nullopt);
    return storeEntry(object.view().key,
                      std::vector<std::byte> { object.bytes().begin(), object.bytes().end() });
}

core::async::Task<std::expected<StoreOutcome, StorageError>> Cache::store(VerifiedObject&& object)
{
    if (!isReadable(object))
        return storeEntry(object.view().key, std::nullopt);
    auto const key = object.view().key;
    return storeEntry(key, std::move(object).release());
}

core::async::Task<std::expected<StoreOutcome, StorageError>> Cache::storeEntry(
    CacheKey key, std::optional<std::vector<std::byte>> bytes)
{
    if (!bytes)
        co_return StoreOutcome::SkippedTooLarge;
    auto written = co_await _storage.write(key, std::move(*bytes));
    if (!written)
    {
        _storeFailures.fetch_add(1, std::memory_order_relaxed);
        co_return std::unexpected { std::move(written.error()) };
    }
    co_await evict();
    co_return StoreOutcome::Stored;
}

MacKey const& Cache::key() const noexcept
{
    return _key;
}

CacheStatistics Cache::statistics() const noexcept
{
    auto housekeepingFailures = std::array<std::uint64_t, HousekeepingStepCount> {};
    for (auto const step: std::views::iota(std::size_t { 0 }, HousekeepingStepCount))
        housekeepingFailures[step] = _housekeepingFailures[step].load(std::memory_order_relaxed);
    return CacheStatistics {
        .hits = _hits.load(std::memory_order_relaxed),
        .misses = _misses.load(std::memory_order_relaxed),
        .removedCorrupt = _removedCorrupt.load(std::memory_order_relaxed),
        .evicted = _evicted.load(std::memory_order_relaxed),
        .storeFailures = _storeFailures.load(std::memory_order_relaxed),
        .housekeepingFailures = housekeepingFailures,
    };
}

void Cache::countFailure(HousekeepingStep step) noexcept
{
    _housekeepingFailures[static_cast<std::size_t>(step)].fetch_add(1, std::memory_order_relaxed);
}

core::async::Task<LookupResult> Cache::missed(CacheKey key, MissReason reason, EntryDisposition disposition)
{
    _misses.fetch_add(1, std::memory_order_relaxed);
    // One that stays (held open by another program) is a miss again on its next lookup.
    if (disposition == EntryDisposition::Remove)
        if (auto const removed = co_await _storage.remove(key); removed)
            _removedCorrupt.fetch_add(1, std::memory_order_relaxed);
    co_return LookupResult { Miss { .reason = reason } };
}

core::async::Task<void> Cache::evict()
{
    // Housekeeping: a sweep that fails leaves the temporaries for the next store's.
    if (auto const swept = co_await _storage.removeTemporariesOlderThan(
            detail::fileTimeOf(_clock.now() - _config.staleTemporaryAge));
        !swept)
        countFailure(HousekeepingStep::Sweep);

    // Over maxTotalBytes, the oldest go until the total is at most the target; each round sees only the
    // evictionBatch oldest, so further rounds rescan for the next ones (D12).
    auto const target = evictionTargetOf(_config.maxTotalBytes);
    auto threshold = _config.maxTotalBytes;
    for ([[maybe_unused]] auto const round: std::views::iota(std::uint32_t { 0 }, _config.maxEvictionRounds))
    {
        auto const scan = co_await _storage.scan(_config.evictionBatch);
        if (!scan)
        {
            countFailure(HousekeepingStep::Scan);
            co_return;
        }
        if (scan->totalBytes <= threshold)
            co_return;
        threshold = target;
        auto total = scan->totalBytes;
        auto removedThisRound = std::uint64_t { 0 };
        for (auto const& entry: scan->oldest)
        {
            if (total <= target)
                co_return;
            // One that stays (held open by another program) is skipped for the next oldest.
            if (auto const removed = co_await _storage.remove(entry.key); removed)
            {
                total -= std::min(total, entry.bytes);
                ++removedThisRound;
                _evicted.fetch_add(1, std::memory_order_relaxed);
            }
        }
        // A round that removed nothing would see the same entries again.
        if (removedThisRound == 0)
            co_return;
    }
}

} // namespace isoline::cache
