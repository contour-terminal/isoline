// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file
/// Where the cache keeps its entries (spec §14 rule 9): the storage interface, its errors, and the layout
/// of a cache directory (D12). An entry is opaque bytes here; what makes it trustworthy (its MAC) is the
/// Cache's to check.

#include <core/async/Task.hpp>
#include <core/fs/AccessScope.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/FsError.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/cache/CacheKey.hpp>

namespace isoline::cache
{

/// Why a storage operation failed. The enumerators are the rows of StorageErrorTable, in the same order;
/// adding an error is appending an enumerator here and a row there.
enum class StorageErrorCode : std::uint8_t
{
    Unavailable,   ///< The cache directory, or one of its own directories, could not be opened or created.
    TooLarge,      ///< The entry is larger than the read allowed; nothing of it was read.
    Io,            ///< The file system refused an operation on an entry or a temporary.
    Exposed,       ///< Someone other than its owner may reach a directory of the cache.
    ForeignOwner,  ///< Another user owns a directory of the cache, and so may change who reaches it.
    AccessUnknown, ///< The file system cannot say who may reach a directory of the cache: fail closed.
    NotADirectory, ///< A component of the cache directory is something else: a link, a file.
    /// Another program holds the entry open without sharing its deletion (a reader outside core-cpp, an
    /// antivirus scanner, a backup, an SMB client), so it can be neither replaced nor removed now. Not a
    /// failure of the cache: the entry present stays as it was.
    Contended,
};

/// The last StorageErrorCode enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastStorageErrorCode = StorageErrorCode::Contended;

/// One storage error and the words that describe it.
struct StorageErrorRow
{
    StorageErrorCode code;   ///< The error; equal to the row's index.
    std::string_view reason; ///< What is wrong, after the name of what it is wrong with.
};

/// Every storage error, one row each, in StorageErrorCode order.
inline constexpr auto StorageErrorTable = std::to_array<StorageErrorRow>({
    { .code = StorageErrorCode::Unavailable, .reason = "cannot be opened or created" },
    { .code = StorageErrorCode::TooLarge, .reason = "is larger than allowed" },
    { .code = StorageErrorCode::Io, .reason = "cannot be read or written" },
    { .code = StorageErrorCode::Exposed, .reason = "readable or writable by others" },
    { .code = StorageErrorCode::ForeignOwner, .reason = "owned by another user" },
    { .code = StorageErrorCode::AccessUnknown, .reason = "the file system cannot report who may access it" },
    { .code = StorageErrorCode::NotADirectory, .reason = "is not a directory" },
    { .code = StorageErrorCode::Contended, .reason = "is held open by another program" },
});

static_assert(StorageErrorTable.size()
                      == static_cast<std::size_t>(std::to_underlying(LastStorageErrorCode)) + 1
                  && std::ranges::all_of(std::views::iota(std::size_t { 0 }, StorageErrorTable.size()),
                                         [](std::size_t index) {
                                             return static_cast<std::size_t>(
                                                        std::to_underlying(StorageErrorTable[index].code))
                                                    == index;
                                         }),
              "StorageErrorTable must hold one row per StorageErrorCode, at the index of its enumerator");

/// @param code A storage error.
/// @return Its row's reason in StorageErrorTable.
[[nodiscard]] constexpr std::string_view reasonOf(StorageErrorCode code) noexcept
{
    return StorageErrorTable[static_cast<std::size_t>(code)].reason;
}

/// Why a storage operation failed, and about what.
struct StorageError
{
    StorageErrorCode code = StorageErrorCode::Io; ///< What is wrong.
    /// What it is wrong with, relative to the base the storage was opened beneath, `/`-separated; empty
    /// for storage that has no files.
    std::string path;
    std::optional<core::fs::FsError> cause; ///< The file system's error, where one refused a step.

    /// @return The path, the error's reason, and the cause where there is one, for a diagnostic.
    [[nodiscard]] std::string describe() const;
};

/// One entry as a scan saw it.
struct StoredEntry
{
    CacheKey key {};             ///< Its name.
    std::uint64_t bytes = 0;     ///< Its size.
    core::fs::FileTime lastUsed; ///< When it was last written or touched, by the storage's clock.

    /// Equal when every field is.
    [[nodiscard]] bool operator==(StoredEntry const&) const = default;
};

/// What a scan found. Every entry is counted; only the `oldestWanted` least recently used are returned
/// (kept in a bounded heap, so memory is bounded by `oldestWanted`, not by the directory), oldest first,
/// entries of one age ordered by key.
struct StorageScan
{
    std::uint64_t totalBytes = 0; ///< The size of every entry, summed.
    std::uint64_t entryCount = 0; ///< How many entries there are.
    std::uint64_t foreignNames =
        0; ///< How many names are no entry's: left alone, never counted, never removed.
    std::vector<StoredEntry> oldest; ///< The least recently used entries, oldest first.
};

/// Where the cache keeps its entries. Every operation is a coroutine (D13); a failure is a value.
///
/// Every implementation's operations may be called concurrently, from several threads and coroutines: each
/// serializes what it shares (its random source included), so what it is constructed with need not be
/// thread-safe beyond being readable (the clock).
class ICacheStorage
{
  public:
    ICacheStorage() = default;
    ICacheStorage(ICacheStorage const&) = delete;
    ICacheStorage(ICacheStorage&&) = delete;
    ICacheStorage& operator=(ICacheStorage const&) = delete;
    ICacheStorage& operator=(ICacheStorage&&) = delete;
    virtual ~ICacheStorage() = default;

    /// Reads the entry @p key.
    /// @param key The entry's name.
    /// @param maxBytes The most it may hold.
    /// @return Its bytes; nullopt where it is absent, or is no regular file (a link, a FIFO, a directory,
    ///         decided on the open handle, never by name); TooLarge, with nothing read, where it holds more
    ///         than @p maxBytes.
    [[nodiscard]] virtual core::async::Task<
        std::expected<std::optional<std::vector<std::byte>>, StorageError>>
    read(CacheKey key, std::uint64_t maxBytes) = 0;

    /// Writes the entry @p key, replacing what it held. Atomic: a reader sees the old entry, the new one, or
    /// none, never a part of one; where the write fails, the old entry (or none) is what remains. Its time
    /// of last use is the storage's clock's now.
    ///
    /// StorageErrorCode::Contended means another program holds the present entry open, so it could not be
    /// replaced: **not stored, and the present entry stays**. The caller (Cache::store, Task 7) logs that at
    /// debug level, warns no user, and never reports it as stored.
    /// @param key The entry's name.
    /// @param bytes What it holds.
    /// @return Nothing, or why it was not written.
    [[nodiscard]] virtual core::async::Task<std::expected<void, StorageError>> write(
        CacheKey key, std::vector<std::byte> bytes) = 0;

    /// Marks the entry @p key used now, by the storage's clock (never the file system's own). An absent
    /// entry (one evicted meanwhile) is no failure.
    /// @param key The entry's name.
    /// @return Nothing, or why its time was not set.
    [[nodiscard]] virtual core::async::Task<std::expected<void, StorageError>> touch(CacheKey key) = 0;

    /// Removes the entry @p key. An absent entry (one removed meanwhile) is no failure.
    ///
    /// StorageErrorCode::Contended means another program holds it open, so it stays for now. Eviction
    /// (Cache, Task 7) skips such an entry and goes on with the next oldest, rather than abort; a corrupt
    /// entry that stays is a miss again on its next lookup.
    /// @param key The entry's name.
    /// @return Nothing, or why it was not removed.
    [[nodiscard]] virtual core::async::Task<std::expected<void, StorageError>> remove(CacheKey key) = 0;

    /// Counts every entry, and keeps the @p oldestWanted least recently used.
    /// @param oldestWanted How many of the oldest entries to return.
    /// @return What the scan found, or why the entries could not be listed.
    [[nodiscard]] virtual core::async::Task<std::expected<StorageScan, StorageError>> scan(
        std::uint32_t oldestWanted) = 0;

    /// Removes what writers that died left behind: temporaries last modified before @p cutoff.
    /// @param cutoff The storage clock's time before which a temporary is stale.
    /// @return How many were removed, or why the temporaries could not be listed.
    [[nodiscard]] virtual core::async::Task<std::expected<std::uint32_t, StorageError>>
    removeTemporariesOlderThan(core::fs::FileTime cutoff) = 0;
};

/// The directories a cache directory holds. The enumerators are the rows of StorageLayout, in order.
enum class StorageDirectory : std::uint8_t
{
    Objects,     ///< The entries, each under its final name.
    Temporaries, ///< Entries being written, before they are renamed onto their final names.
};

/// The last StorageDirectory enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastStorageDirectory = StorageDirectory::Temporaries;

/// One directory of a cache directory, and the names of the files it holds: a fixed number of lowercase
/// hex digits, then a suffix. Every other name in it is foreign, and left alone.
struct StorageDirectoryRow
{
    StorageDirectory directory; ///< The directory; equal to the row's index.
    std::string_view name;      ///< Its name in the cache directory.
    std::size_t hexDigits;      ///< How many hex digits a file's name in it begins with.
    std::string_view suffix;    ///< What a file's name in it ends with.
};

/// A cache directory (D12): `objects/<64 hex of the key>.isoline` and `tmp/<32 hex random>.partial`.
inline constexpr auto StorageLayout = std::to_array<StorageDirectoryRow>({
    { .directory = StorageDirectory::Objects,
      .name = "objects",
      .hexDigits = CacheKeyHexDigits,
      .suffix = ".isoline" },
    { .directory = StorageDirectory::Temporaries, .name = "tmp", .hexDigits = 32, .suffix = ".partial" },
});

static_assert(StorageLayout.size() == static_cast<std::size_t>(std::to_underlying(LastStorageDirectory)) + 1
                  && std::ranges::all_of(std::views::iota(std::size_t { 0 }, StorageLayout.size()),
                                         [](std::size_t index) {
                                             return static_cast<std::size_t>(
                                                        std::to_underlying(StorageLayout[index].directory))
                                                    == index;
                                         }),
              "StorageLayout must hold one row per StorageDirectory, at the index of its enumerator");

/// @param directory A directory of a cache directory.
/// @return Its row in StorageLayout.
[[nodiscard]] constexpr StorageDirectoryRow const& storageDirectoryRowOf(StorageDirectory directory) noexcept
{
    return StorageLayout[static_cast<std::size_t>(directory)];
}

} // namespace isoline::cache
