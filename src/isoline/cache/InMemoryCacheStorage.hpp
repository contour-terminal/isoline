// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/platform/Clock.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <mutex>
#include <optional>
#include <vector>

#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/CacheStorage.hpp>

namespace isoline::cache
{

/// Storage in the process's memory: for an embedder that keeps nothing on disk, and for tests of what is
/// built on storage. It has no temporaries and no foreign names. Its operations may be called from several
/// threads at once.
class InMemoryCacheStorage final: public ICacheStorage
{
  public:
    /// @param clock What each write's and touch's time of last use is read from; outlives the storage.
    explicit InMemoryCacheStorage(core::platform::IWallClock const& clock) noexcept;

    [[nodiscard]] core::async::Task<std::expected<std::optional<std::vector<std::byte>>, StorageError>> read(
        CacheKey key, std::uint64_t maxBytes) override;
    [[nodiscard]] core::async::Task<std::expected<void, StorageError>> write(
        CacheKey key, std::vector<std::byte> bytes) override;
    [[nodiscard]] core::async::Task<std::expected<void, StorageError>> touch(CacheKey key) override;
    [[nodiscard]] core::async::Task<std::expected<void, StorageError>> remove(CacheKey key) override;
    [[nodiscard]] core::async::Task<std::expected<StorageScan, StorageError>> scan(
        std::uint32_t oldestWanted) override;
    [[nodiscard]] core::async::Task<std::expected<std::uint32_t, StorageError>> removeTemporariesOlderThan(
        core::fs::FileTime cutoff) override;

  private:
    /// One entry.
    struct Entry
    {
        std::vector<std::byte> bytes; ///< What it holds.
        core::fs::FileTime lastUsed;  ///< When it was last written or touched.
    };

    core::platform::IWallClock const& _clock; ///< Where times of last use come from.
    std::mutex _mutex;                        ///< Guards _entries.
    std::map<CacheKey, Entry> _entries;       ///< Every entry, by name.
};

} // namespace isoline::cache
