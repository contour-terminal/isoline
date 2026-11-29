// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/InMemoryCacheStorage.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include <isoline/cache/detail/FileTime.hpp>
#include <isoline/cache/detail/StorageSupport.hpp>

namespace isoline::cache
{

InMemoryCacheStorage::InMemoryCacheStorage(core::platform::IWallClock const& clock) noexcept: _clock { clock }
{
}

core::async::Task<std::expected<std::optional<std::vector<std::byte>>, StorageError>> InMemoryCacheStorage::
    read(CacheKey key, std::uint64_t maxBytes)
{
    auto const lock = std::scoped_lock { _mutex };
    auto const entry = _entries.find(key);
    if (entry == _entries.end())
        co_return std::optional<std::vector<std::byte>> {};
    if (entry->second.bytes.size() > maxBytes)
        co_return std::unexpected { StorageError {
            .code = StorageErrorCode::TooLarge, .path = {}, .cause = {} } };
    co_return std::optional { entry->second.bytes };
}

core::async::Task<std::expected<void, StorageError>> InMemoryCacheStorage::write(CacheKey key,
                                                                                 std::vector<std::byte> bytes)
{
    auto const lock = std::scoped_lock { _mutex };
    _entries.insert_or_assign(
        key, Entry { .bytes = std::move(bytes), .lastUsed = detail::fileTimeOf(_clock.now()) });
    co_return std::expected<void, StorageError> {};
}

core::async::Task<std::expected<void, StorageError>> InMemoryCacheStorage::touch(CacheKey key)
{
    auto const lock = std::scoped_lock { _mutex };
    if (auto const entry = _entries.find(key); entry != _entries.end())
        entry->second.lastUsed = detail::fileTimeOf(_clock.now());
    co_return std::expected<void, StorageError> {};
}

core::async::Task<std::expected<void, StorageError>> InMemoryCacheStorage::remove(CacheKey key)
{
    auto const lock = std::scoped_lock { _mutex };
    _entries.erase(key);
    co_return std::expected<void, StorageError> {};
}

core::async::Task<std::expected<StorageScan, StorageError>> InMemoryCacheStorage::scan(
    std::uint32_t oldestWanted)
{
    auto const lock = std::scoped_lock { _mutex };
    auto result = StorageScan {};
    auto oldest = detail::OldestEntries { oldestWanted };
    for (auto const& [key, entry]: _entries)
    {
        result.totalBytes += entry.bytes.size();
        ++result.entryCount;
        oldest.offer(StoredEntry { .key = key, .bytes = entry.bytes.size(), .lastUsed = entry.lastUsed });
    }
    result.oldest = oldest.takeOldestFirst();
    co_return result;
}

core::async::Task<std::expected<std::uint32_t, StorageError>> InMemoryCacheStorage::
    removeTemporariesOlderThan([[maybe_unused]] core::fs::FileTime cutoff)
{
    // A write here is one assignment under the lock: there is never a temporary to leave behind.
    co_return std::uint32_t { 0 };
}

} // namespace isoline::cache
