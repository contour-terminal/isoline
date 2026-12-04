// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file
/// What the storage tests share: keys and contents to store, and a fixture that builds either storage over
/// the in-memory file system, with a clock of the storage's own, apart from the file system's.

#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/platform/Clock.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/CacheStorage.hpp>
#include <isoline/cache/testing/CacheTestSupport.hpp>
#include <isoline/testing/FileSystemFixtures.hpp>

namespace isoline::cache::testing
{

/// @param number Which key.
/// @return A key every byte of which is @p number, so that keys order as their numbers do.
[[nodiscard]] CacheKey keyNumbered(std::uint8_t number) noexcept;

/// @param size How many bytes.
/// @param fill What each of them is.
/// @return The contents of an entry.
[[nodiscard]] std::vector<std::byte> contentsOf(std::size_t size, std::uint8_t fill);

/// @param seconds Seconds since the epoch.
/// @return That file time.
[[nodiscard]] core::fs::FileTime fileTimeAt(std::int64_t seconds) noexcept;

/// The storages the contract holds for.
enum class StorageKind : std::uint8_t
{
    InMemory,  ///< InMemoryCacheStorage.
    Directory, ///< DirectoryCacheStorage over the in-memory file system, at StorageFixture::CachePath.
};

/// @return The kind's name, for a case's report.
[[nodiscard]] std::string_view nameOf(StorageKind kind) noexcept;

/// One storage of @c kind, its own clock at the epoch until a case moves it. The file system's clock stays
/// where it is, so a time the storage took from the file system instead is told apart.
class StorageFixture
{
  public:
    /// The cache directory's components beneath the model's root.
    static constexpr auto CachePath = std::to_array<std::string_view>({ "user", "isoline" });

    /// @param kind Which storage.
    explicit StorageFixture(StorageKind kind);

    /// @param task A task over this fixture's storage.
    /// @return Its result, once it completed.
    template <typename T>
    [[nodiscard]] T run(core::async::Task<T> task)
    {
        return _fileSystem.run(std::move(task));
    }

    /// @return The storage.
    [[nodiscard]] ICacheStorage& storage() noexcept { return *_storage; }

    /// Sets the storage's clock to @p seconds since the epoch.
    /// @param seconds The time.
    void setTime(std::int64_t seconds) noexcept;

    /// @return The in-memory file system, which a directory storage lies in.
    [[nodiscard]] isoline::testing::MemoryFileSystemFixture& fileSystem() noexcept { return _fileSystem; }

    /// @return The cache directory's components, as DirectoryCacheStorage::open() takes them.
    [[nodiscard]] static std::vector<std::string> cachePath();

  private:
    /// @return The storage of @p kind, over this fixture's file system and clock.
    [[nodiscard]] std::unique_ptr<ICacheStorage> makeStorage(StorageKind kind);

    isoline::testing::MemoryFileSystemFixture _fileSystem; ///< Where a directory storage lies.
    core::platform::ManualWallClock _clock;                ///< The storage's clock.
    CountingRandom _random { 1 };                          ///< Where temporaries' names come from.
    std::unique_ptr<core::fs::IDescriptor> _base;          ///< The model's root, for a directory storage.
    std::unique_ptr<ICacheStorage> _storage;               ///< The storage.
};

} // namespace isoline::cache::testing
