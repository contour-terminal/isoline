// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Random.hpp>
#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/platform/Clock.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/CacheStorage.hpp>

namespace isoline::cache
{

/// Storage in a cache directory of the user's own (D12): `objects/<64 hex of the key>.isoline`, written
/// through `tmp/<32 hex random>.partial` and renamed onto its name, so that a reader never sees a part of an
/// entry and two writers of one entry need no lock (the last rename wins, and both wrote the same bytes).
///
/// Every operation goes through the descriptors it holds of the cache directory and of its two directories,
/// never through a path from above them: a rename of the cache directory, or a link planted on the path to
/// it, changes nothing it touches. Nothing inside is followed: each entry and temporary is opened with
/// SymlinkPolicy::NoFollow and decided on that open handle (a link, a FIFO, a directory in an entry's
/// place is a miss, never its target's bytes, never a hang). Its operations may be called concurrently (it
/// serializes its draws from @c random, which need not be thread-safe), and may run concurrently with
/// another storage's, in this process or another, on the same directory.
///
/// Concurrent operations call the descriptors it holds concurrently: openAt(), statAt(), setTimesAt(),
/// renameAt(), unlinkFileAt() and readDirectory() of objects/ and tmp/, each on a stream or a child of its
/// own. core-fs's IDescriptor states no guarantee for that; the storage relies on what its implementations
/// do: the native ones make each call one system call on the held handle and keep no state between calls
/// but the append lock, which they lock, and the in-memory model locks its state. Serializing them here
/// would hold a lock across an await. DirectoryStorage.oneStorageServesManyThreads checks it under TSan.
class DirectoryCacheStorage final: public ICacheStorage
{
    /// Admits only open() to the constructor.
    struct OpenedTag
    {
    };

  public:
    /// The directories a storage holds descriptors of, in StorageLayout order.
    using Directories = std::array<std::unique_ptr<core::fs::IDescriptor>, StorageLayout.size()>;

    /// Opens, creating owner-only what is missing (its parents included), the cache directory @p path
    /// beneath @p base, and its objects/ and tmp/ (D12).
    ///
    /// @p base is the caller's to have opened, by the operating system's own path resolution, so the links
    /// above it are the user's and followed; every component of @p path, and everything beneath it, is
    /// walked with SymlinkPolicy::NoFollow. Each directory this call creates, the cache directory always,
    /// and objects/ and tmp/ always are decided on their open handles: a directory that someone other than
    /// its owner may reach, another user owns, or whose access the file system cannot report, is refused.
    /// Existing parents are not judged. @p base, @p random and @p clock are borrowed: each outlives the
    /// returned task, and @p random and @p clock the storage.
    /// @param base The directory the cache directory lies beneath; it needs Read and MutateDirectory.
    /// @param path The cache directory's components below @p base, outermost first: at least one, each a
    ///        single name (anything else is a contract violation).
    /// @param random What temporaries' names are drawn from.
    /// @param clock What every entry's time of last use is set from.
    /// @return The storage, or why the cache directory cannot be used.
    [[nodiscard]] static core::async::Task<
        std::expected<std::unique_ptr<DirectoryCacheStorage>, StorageError>>
    open(core::fs::IDescriptor& base,
         std::vector<std::string> path,
         core::IRandom& random,
         core::platform::IWallClock const& clock);

    /// What open() constructs: complete, every descriptor open and decided on.
    /// @param tag Admits only open().
    /// @param root The cache directory.
    /// @param directories Its directories, in StorageLayout order.
    /// @param rootPath The cache directory's path below the base, for diagnostics.
    /// @param random What temporaries' names are drawn from.
    /// @param clock What every entry's time of last use is set from.
    DirectoryCacheStorage(OpenedTag tag,
                          std::unique_ptr<core::fs::IDescriptor> root,
                          Directories directories,
                          std::string rootPath,
                          core::IRandom& random,
                          core::platform::IWallClock const& clock) noexcept;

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
    /// open(), with what it borrows passed as pointers, as a coroutine's borrowed parameters are.
    [[nodiscard]] static core::async::Task<
        std::expected<std::unique_ptr<DirectoryCacheStorage>, StorageError>>
    openBeneath(core::fs::IDescriptor* base,
                std::vector<std::string> path,
                core::IRandom* random,
                core::platform::IWallClock const* clock);

    /// @param directory One of the cache directory's directories.
    /// @return Its descriptor.
    [[nodiscard]] core::fs::IDescriptor& directory(StorageDirectory directory) const noexcept;

    /// @param directory One of the cache directory's directories.
    /// @param name A name in it.
    /// @return Their path below the base, for diagnostics.
    [[nodiscard]] std::string pathOf(StorageDirectory directory, std::string const& name) const;

    /// @param directory One of the cache directory's directories.
    /// @param name A name in it.
    /// @param cause What refused the step.
    /// @return An Io error about them.
    [[nodiscard]] StorageError ioError(StorageDirectory directory,
                                       std::string const& name,
                                       core::fs::FsError cause) const;

    /// @param directory One of the cache directory's directories.
    /// @param name The entry in it a rename or a removal was refused for.
    /// @param cause What refused it.
    /// @return Contended where detail::contendedErrors() names the refusal (another program holds the entry
    ///         open), else an Io error.
    [[nodiscard]] StorageError refusalOf(StorageDirectory directory,
                                         std::string const& name,
                                         core::fs::FsError cause) const;

    /// Writes @p bytes to the new temporary @p name and renames it onto the entry @p entryName.
    [[nodiscard]] core::async::Task<std::expected<void, StorageError>> publish(
        std::unique_ptr<core::fs::IDescriptor> temporary,
        std::string name,
        std::string entryName,
        std::vector<std::byte> bytes);

    std::unique_ptr<core::fs::IDescriptor>
        _root;                                ///< The cache directory, which every operation descends from.
    Directories _directories;                 ///< Its directories, in StorageLayout order.
    std::string _rootPath;                    ///< Its path below the base, for diagnostics.
    core::IRandom& _random;                   ///< Where temporaries' names come from; under _randomMutex.
    std::mutex _randomMutex;                  ///< Serializes _random, which need not be thread-safe.
    core::platform::IWallClock const& _clock; ///< Where times of last use come from.
};

} // namespace isoline::cache
