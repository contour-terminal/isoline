// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/DirectoryCacheStorage.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/cache/detail/ContendedErrors.hpp>
#include <isoline/cache/detail/FileTime.hpp>
#include <isoline/cache/detail/Hex.hpp>
#include <isoline/cache/detail/OwnerOnlyDirectory.hpp>
#include <isoline/cache/detail/PathNames.hpp>
#include <isoline/cache/detail/StaleTemporaries.hpp>
#include <isoline/cache/detail/StorageSupport.hpp>

namespace isoline::cache
{

namespace
{
    using core::async::Task;
    using core::fs::DescriptorFlags;
    using core::fs::DescriptorType;
    using core::fs::FsError;
    using core::fs::FsErrorCode;
    using core::fs::IDescriptor;
    using core::fs::OpenFlags;
    using core::fs::SymlinkPolicy;

    /// The most bytes one read or write asks for: what an entry costs beyond its own size is bounded by it.
    constexpr auto TransferChunkBytes = std::size_t { 1 } << 20U;

    /// How often a temporary's name is drawn again where another writer holds the one drawn.
    constexpr auto TemporaryNameAttempts = 4;

    /// The random bytes a temporary's name spells, two hex digits each (StorageLayout's row for tmp/).
    constexpr auto TemporaryNameRandomBytes =
        storageDirectoryRowOf(StorageDirectory::Temporaries).hexDigits / 2;

    /// How a refused directory of the cache is reported: each of the walk's refusals as its storage error.
    struct DirectoryRefusalRow
    {
        detail::DirectoryRefusal refusal; ///< The walk's refusal; equal to the row's index.
        StorageErrorCode error;           ///< What the storage reports.
    };

    constexpr auto DirectoryRefusals = std::to_array<DirectoryRefusalRow>({
        { .refusal = detail::DirectoryRefusal::Exposed, .error = StorageErrorCode::Exposed },
        { .refusal = detail::DirectoryRefusal::ForeignOwner, .error = StorageErrorCode::ForeignOwner },
        { .refusal = detail::DirectoryRefusal::AccessUnknown, .error = StorageErrorCode::AccessUnknown },
        { .refusal = detail::DirectoryRefusal::NotADirectory, .error = StorageErrorCode::NotADirectory },
        { .refusal = detail::DirectoryRefusal::Unopenable, .error = StorageErrorCode::Unavailable },
        { .refusal = detail::DirectoryRefusal::Uncreatable, .error = StorageErrorCode::Unavailable },
        { .refusal = detail::DirectoryRefusal::Unstatable, .error = StorageErrorCode::Unavailable },
    });

    /// An entry whose open answers one of these is a miss: absent, or something other than a regular file
    /// in its place (a link, which NoFollow refuses to open; a directory).
    constexpr auto EntryMissOpenErrors = std::to_array<FsErrorCode>({
        FsErrorCode::NoEntry,
        FsErrorCode::Loop,
        FsErrorCode::IsDirectory,
    });

    [[nodiscard]] std::unexpected<StorageError> refuse(StorageErrorCode code,
                                                       std::string path,
                                                       std::optional<FsError> cause = std::nullopt)
    {
        return std::unexpected { StorageError {
            .code = code, .path = std::move(path), .cause = std::move(cause) } };
    }

    /// @return Whether @p name is one @p row's files are named by: its hex digits, then its suffix.
    [[nodiscard]] bool isNameOf(StorageDirectoryRow const& row, std::string_view name) noexcept
    {
        return name.size() == row.hexDigits + row.suffix.size() && name.ends_with(row.suffix)
               && detail::isLowerHex(name.substr(0, row.hexDigits));
    }

    [[nodiscard]] std::string entryNameOf(CacheKey const& key)
    {
        return toHex(key) + std::string { storageDirectoryRowOf(StorageDirectory::Objects).suffix };
    }

    [[nodiscard]] std::optional<CacheKey> keyOfEntryName(std::string_view name) noexcept
    {
        auto const& row = storageDirectoryRowOf(StorageDirectory::Objects);
        if (!isNameOf(row, name))
            return std::nullopt;
        return parseCacheKey(name.substr(0, row.hexDigits));
    }

    static_assert(detail::coversEveryRefusal(DirectoryRefusals),
                  "DirectoryRefusals must hold one row per DirectoryRefusal, at the index of its enumerator");

    /// @return @p failure as the storage reports it (DirectoryRefusals).
    [[nodiscard]] std::unexpected<StorageError> directoryRefusalOf(detail::DirectoryFailure failure)
    {
        auto const error =
            DirectoryRefusals[static_cast<std::size_t>(std::to_underlying(failure.refusal))].error;
        return refuse(error, std::move(failure.path), std::move(failure.cause));
    }

    /// @return Whether @p name is a temporary's: StorageLayout's hex digits and suffix for tmp/.
    [[nodiscard]] bool isTemporaryName(std::string_view name) noexcept
    {
        return isNameOf(storageDirectoryRowOf(StorageDirectory::Temporaries), name);
    }

    /// @return The temporary's name for @p random bytes of it.
    [[nodiscard]] std::string temporaryNameOf(std::span<std::byte const> random)
    {
        auto name = std::string {};
        detail::appendLowerHex(name, random);
        name += storageDirectoryRowOf(StorageDirectory::Temporaries).suffix;
        return name;
    }
} // namespace

DirectoryCacheStorage::DirectoryCacheStorage([[maybe_unused]] OpenedTag tag,
                                             std::unique_ptr<core::fs::IDescriptor> root,
                                             Directories directories,
                                             std::string rootPath,
                                             core::IRandom& random,
                                             core::platform::IWallClock const& clock) noexcept:
    _root { std::move(root) },
    _directories { std::move(directories) },
    _rootPath { std::move(rootPath) },
    _random { random },
    _clock { clock }
{
}

Task<std::expected<std::unique_ptr<DirectoryCacheStorage>, StorageError>> DirectoryCacheStorage::open(
    core::fs::IDescriptor& base,
    std::vector<std::string> path,
    core::IRandom& random,
    core::platform::IWallClock const& clock)
{
    Require(!path.empty());
    Require(std::ranges::all_of(path, detail::isNativeName));
    return openBeneath(&base, std::move(path), &random, &clock);
}

Task<std::expected<std::unique_ptr<DirectoryCacheStorage>, StorageError>> DirectoryCacheStorage::openBeneath(
    core::fs::IDescriptor* base,
    std::vector<std::string> path,
    core::IRandom* random,
    core::platform::IWallClock const* clock)
{
    auto walked = co_await detail::walkOwnerOnlyDirectories(base, std::move(path));
    if (!walked)
        co_return directoryRefusalOf(std::move(walked).error());
    auto root = std::move(walked->owned);
    auto rootPath = std::move(walked->path);

    auto directories = Directories {};
    for (auto const& row: StorageLayout)
    {
        auto opened = co_await detail::openOwnerOnlyDirectory(root.get(),
                                                              std::string { row.name },
                                                              detail::joined(rootPath, row.name),
                                                              detail::Judgement::Always);
        if (!opened)
            co_return directoryRefusalOf(std::move(opened).error());
        directories[static_cast<std::size_t>(row.directory)] = std::move(*opened);
    }
    co_return std::make_unique<DirectoryCacheStorage>(
        OpenedTag {}, std::move(root), std::move(directories), std::move(rootPath), *random, *clock);
}

core::fs::IDescriptor& DirectoryCacheStorage::directory(StorageDirectory directory) const noexcept
{
    return *_directories[static_cast<std::size_t>(directory)];
}

std::string DirectoryCacheStorage::pathOf(StorageDirectory directory, std::string const& name) const
{
    return detail::joined(detail::joined(_rootPath, storageDirectoryRowOf(directory).name), name);
}

StorageError DirectoryCacheStorage::refusalOf(StorageDirectory directory,
                                              std::string const& name,
                                              core::fs::FsError cause) const
{
    auto const contended =
        std::ranges::find(detail::contendedErrors(), cause.code) != detail::contendedErrors().end();
    return StorageError { .code = contended ? StorageErrorCode::Contended : StorageErrorCode::Io,
                          .path = pathOf(directory, name),
                          .cause = std::move(cause) };
}

StorageError DirectoryCacheStorage::ioError(StorageDirectory directory,
                                            std::string const& name,
                                            core::fs::FsError cause) const
{
    return StorageError { .code = StorageErrorCode::Io,
                          .path = pathOf(directory, name),
                          .cause = std::move(cause) };
}

Task<std::expected<std::optional<std::vector<std::byte>>, StorageError>> DirectoryCacheStorage::read(
    CacheKey key, std::uint64_t maxBytes)
{
    using Result = std::expected<std::optional<std::vector<std::byte>>, StorageError>;
    auto const name = entryNameOf(key);
    auto opened = co_await directory(StorageDirectory::Objects)
                      .openAt(SymlinkPolicy::NoFollow, name, OpenFlags::None, DescriptorFlags::Read);
    if (!opened)
    {
        if (std::ranges::find(EntryMissOpenErrors, opened.error().code) != EntryMissOpenErrors.end())
            co_return Result { std::nullopt };
        co_return std::unexpected { ioError(StorageDirectory::Objects, name, opened.error()) };
    }
    auto& entry = **opened;

    // Decided on the handle that is then read: whatever the name was swapped for after the open is not
    // what this reads, and a FIFO or a device in the entry's place is never read from (it could block).
    auto const stat = co_await entry.stat();
    if (!stat)
        co_return std::unexpected { ioError(StorageDirectory::Objects, name, stat.error()) };
    if (stat->type != DescriptorType::RegularFile)
        co_return Result { std::nullopt };
    if (stat->size > maxBytes)
        co_return refuse(StorageErrorCode::TooLarge, pathOf(StorageDirectory::Objects, name));

    auto bytes = std::vector<std::byte> {};
    // The stated size is already held to maxBytes, so reserving all of it is bounded: one allocation for the
    // whole entry instead of a regrowth and copy per chunk on every warm start. A sparse file that states a
    // huge size is refused above, and one within the cap delivers its zeros on read either way.
    bytes.reserve(static_cast<std::size_t>(stat->size));
    while (true)
    {
        // One byte past the cap is asked for, so that an entry that grew since its stat is still refused.
        // bytes.size() <= maxBytes here, so neither the difference nor the added byte can wrap.
        auto const remaining = maxBytes - bytes.size();
        auto const wanted =
            remaining < TransferChunkBytes ? remaining + 1 : std::uint64_t { TransferChunkBytes };
        auto chunk = co_await entry.read(static_cast<std::size_t>(wanted), bytes.size());
        if (!chunk)
            co_return std::unexpected { ioError(StorageDirectory::Objects, name, chunk.error()) };
        bytes.insert(bytes.end(), chunk->bytes.begin(), chunk->bytes.end());
        if (bytes.size() > maxBytes)
            co_return refuse(StorageErrorCode::TooLarge, pathOf(StorageDirectory::Objects, name));
        if (chunk->end == core::fs::StreamEnd::Reached || chunk->bytes.empty())
            break;
    }
    co_return Result { std::move(bytes) };
}

Task<std::expected<void, StorageError>> DirectoryCacheStorage::write(CacheKey key,
                                                                     std::vector<std::byte> bytes)
{
    auto& temporaries = directory(StorageDirectory::Temporaries);
    auto random = std::array<std::byte, TemporaryNameRandomBytes> {};
    for ([[maybe_unused]] auto const attempt: std::views::iota(0, TemporaryNameAttempts))
    {
        {
            auto const lock = std::scoped_lock { _randomMutex };
            _random.fill(random);
        }
        auto name = temporaryNameOf(random);
        auto created =
            co_await temporaries.openAt(SymlinkPolicy::NoFollow,
                                        name,
                                        OpenFlags::Create | OpenFlags::Exclusive | OpenFlags::OwnerOnly,
                                        DescriptorFlags::Read | DescriptorFlags::Write);
        if (!created && created.error().code == FsErrorCode::Exist)
            continue;
        if (!created)
            co_return std::unexpected { ioError(StorageDirectory::Temporaries, name, created.error()) };
        auto published = co_await publish(std::move(*created), name, entryNameOf(key), std::move(bytes));
        if (!published)
        {
            // Best effort: what is left behind a later removeTemporariesOlderThan() removes.
            [[maybe_unused]] auto const removed = co_await temporaries.unlinkFileAt(name);
        }
        co_return published;
    }
    co_return std::unexpected { ioError(
        StorageDirectory::Temporaries,
        {},
        FsError { .code = FsErrorCode::Exist, .context = "temporary name" }) };
}

Task<std::expected<void, StorageError>> DirectoryCacheStorage::publish(
    std::unique_ptr<core::fs::IDescriptor> temporary,
    std::string name,
    std::string entryName,
    std::vector<std::byte> bytes)
{
    auto offset = std::size_t { 0 };
    while (offset < bytes.size())
    {
        auto const length = std::min(TransferChunkBytes, bytes.size() - offset);
        auto chunk = std::vector<std::byte>(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                                            bytes.begin() + static_cast<std::ptrdiff_t>(offset + length));
        auto const written = co_await temporary->write(std::move(chunk), offset);
        if (!written)
            co_return std::unexpected { ioError(StorageDirectory::Temporaries, name, written.error()) };
        if (*written == 0)
            co_return std::unexpected { ioError(
                StorageDirectory::Temporaries,
                name,
                FsError { .code = FsErrorCode::Io, .context = "write made no progress" }) };
        offset += *written;
    }
    auto const now = detail::fileTimeOf(_clock.now());
    if (auto const timed = co_await temporary->setTimes(now, now); !timed)
        co_return std::unexpected { ioError(StorageDirectory::Temporaries, name, timed.error()) };
    if (auto const synced = co_await temporary->sync(); !synced)
        co_return std::unexpected { ioError(StorageDirectory::Temporaries, name, synced.error()) };
    // Closed before the rename: Windows renames no file this process still holds open without sharing.
    temporary.reset();
    auto const renamed = co_await directory(StorageDirectory::Temporaries)
                             .renameAt(name, &directory(StorageDirectory::Objects), entryName);
    if (!renamed)
        co_return std::unexpected { refusalOf(StorageDirectory::Objects, entryName, renamed.error()) };
    co_return std::expected<void, StorageError> {};
}

Task<std::expected<void, StorageError>> DirectoryCacheStorage::touch(CacheKey key)
{
    auto const name = entryNameOf(key);
    auto const now = detail::fileTimeOf(_clock.now());
    auto const timed =
        co_await directory(StorageDirectory::Objects).setTimesAt(SymlinkPolicy::NoFollow, name, now, now);
    if (!timed && timed.error().code != FsErrorCode::NoEntry)
        co_return std::unexpected { ioError(StorageDirectory::Objects, name, timed.error()) };
    co_return std::expected<void, StorageError> {};
}

Task<std::expected<void, StorageError>> DirectoryCacheStorage::remove(CacheKey key)
{
    auto const name = entryNameOf(key);
    auto const removed = co_await directory(StorageDirectory::Objects).unlinkFileAt(name);
    if (!removed && removed.error().code != FsErrorCode::NoEntry)
        co_return std::unexpected { refusalOf(StorageDirectory::Objects, name, removed.error()) };
    co_return std::expected<void, StorageError> {};
}

Task<std::expected<StorageScan, StorageError>> DirectoryCacheStorage::scan(std::uint32_t oldestWanted)
{
    auto& objects = directory(StorageDirectory::Objects);
    auto stream = co_await objects.readDirectory();
    if (!stream)
        co_return std::unexpected { ioError(StorageDirectory::Objects, {}, stream.error()) };
    auto result = StorageScan {};
    auto oldest = detail::OldestEntries { oldestWanted };
    while (true)
    {
        auto next = co_await (*stream)->next();
        if (!next && next.error().code == FsErrorCode::IllegalByteSequence)
        {
            ++result.foreignNames;
            continue;
        }
        if (!next)
            co_return std::unexpected { ioError(StorageDirectory::Objects, {}, next.error()) };
        if (!*next)
            break;
        auto const key = keyOfEntryName((*next)->name);
        if (!key)
        {
            ++result.foreignNames;
            continue;
        }
        auto const stat = co_await objects.statAt(SymlinkPolicy::NoFollow, (*next)->name);
        if (!stat && stat.error().code == FsErrorCode::NoEntry)
            continue; // Removed since it was listed.
        if (!stat)
            co_return std::unexpected { ioError(StorageDirectory::Objects, (*next)->name, stat.error()) };
        if (stat->type != DescriptorType::RegularFile)
        {
            ++result.foreignNames;
            continue;
        }
        result.totalBytes += stat->size;
        ++result.entryCount;
        oldest.offer(StoredEntry {
            .key = *key, .bytes = stat->size, .lastUsed = stat->modified.value_or(core::fs::FileTime {}) });
    }
    result.oldest = oldest.takeOldestFirst();
    co_return result;
}

Task<std::expected<std::uint32_t, StorageError>> DirectoryCacheStorage::removeTemporariesOlderThan(
    core::fs::FileTime cutoff)
{
    auto removed = co_await detail::removeStaleTemporaries(
        &directory(StorageDirectory::Temporaries), cutoff, isTemporaryName);
    if (!removed)
        co_return std::unexpected { ioError(StorageDirectory::Temporaries, {}, std::move(removed).error()) };
    co_return *removed;
}

} // namespace isoline::cache
