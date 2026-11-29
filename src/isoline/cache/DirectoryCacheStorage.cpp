// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/DirectoryCacheStorage.hpp>

#include <core/Assert.hpp>
#include <core/fs/AccessScope.hpp>
#include <core/fs/PathPolicy.hpp>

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

#include <isoline/cache/KeyCustody.hpp>
#include <isoline/cache/detail/Hex.hpp>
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

    /// What the cache directory and its directories are opened with.
    constexpr auto DirectoryRights = DescriptorFlags::Read | DescriptorFlags::MutateDirectory;

    /// The most bytes one read or write asks for: what an entry costs beyond its own size is bounded by it.
    constexpr auto TransferChunkBytes = std::size_t { 1 } << 20U;

    /// How often a temporary's name is drawn again where another writer holds the one drawn.
    constexpr auto TemporaryNameAttempts = 4;

    /// A directory open that failed with @c code is refused with @c error.
    struct OpenRefusal
    {
        FsErrorCode code;       ///< What the open answered.
        StorageErrorCode error; ///< What the cache directory is refused with.
    };

    /// A link or a file in a directory's place is refused as no directory; anything else as unavailable.
    constexpr auto DirectoryOpenRefusals = std::to_array<OpenRefusal>({
        { .code = FsErrorCode::NotDirectory, .error = StorageErrorCode::NotADirectory },
        { .code = FsErrorCode::Loop, .error = StorageErrorCode::NotADirectory },
    });

    /// One access scope a directory of the cache is refused for. AccessScope::OwnerOnly is the only scope
    /// accepted, so it has no row; a scope with no row is refused as AccessUnknown, failing closed.
    struct AccessRefusal
    {
        std::optional<core::fs::AccessScope>
            scope;              ///< What the handle reported; nullopt where it cannot tell.
        StorageErrorCode error; ///< The refusal.
    };

    /// Every scope a directory of the cache is refused for (Task 5's rows, for the cache directory).
    constexpr auto AccessRefusals = std::to_array<AccessRefusal>({
        { .scope = core::fs::AccessScope::Shared, .error = StorageErrorCode::Exposed },
        { .scope = core::fs::AccessScope::ForeignOwner, .error = StorageErrorCode::ForeignOwner },
        { .scope = std::nullopt, .error = StorageErrorCode::AccessUnknown },
    });

    /// A rename onto an entry or a removal of one refused with one of these is contended, not failed: another
    /// program holds the entry open without sharing its deletion (Windows' sharing violation is Busy; a
    /// reader without FILE_SHARE_DELETE, and Wine, answer Access).
    constexpr auto ContendedErrors = std::to_array<FsErrorCode>({
        FsErrorCode::Busy,
        FsErrorCode::Access,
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

    [[nodiscard]] std::string joined(std::string_view directory, std::string_view name)
    {
        auto path = std::string { directory };
        if (!path.empty())
            path += '/';
        path += name;
        return path;
    }

    /// @return Whether @p name is a single name under the operating system's path policy.
    [[nodiscard]] bool isNativeName(std::string const& name) noexcept
    {
        return isSingleName(name, core::fs::nativePathPolicy());
    }

    /// @return Whether @p name is one @p row's files are named by: its hex digits, then its suffix.
    [[nodiscard]] bool isNameOf(StorageDirectoryRow const& row, std::string_view name) noexcept
    {
        return name.size() == row.hexDigits + row.suffix.size() && name.ends_with(row.suffix)
               && std::ranges::all_of(name.substr(0, row.hexDigits),
                                      [](char digit) { return detail::lowerHexValueOf(digit).has_value(); });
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

    /// @return Nothing for an owner-only directory, else its refusal; a scope without a row fails closed.
    [[nodiscard]] std::optional<StorageErrorCode> accessRefusalOf(
        std::optional<core::fs::AccessScope> access) noexcept
    {
        if (access == core::fs::AccessScope::OwnerOnly)
            return std::nullopt;
        auto const row = std::ranges::find(AccessRefusals, access, &AccessRefusal::scope);
        return row == AccessRefusals.end() ? StorageErrorCode::AccessUnknown : row->error;
    }

    /// Decides on the open @p handle whether its owner alone may reach it. That it is a directory, the open
    /// decided: OpenFlags::Directory with NoFollow opens nothing else.
    [[nodiscard]] Task<std::expected<void, StorageError>> checkDirectory(IDescriptor* handle,
                                                                         std::string path)
    {
        auto const stat = co_await handle->stat();
        if (!stat)
            co_return refuse(StorageErrorCode::Unavailable, std::move(path), stat.error());
        if (auto const refusal = accessRefusalOf(stat->access))
            co_return refuse(*refusal, std::move(path));
        co_return std::expected<void, StorageError> {};
    }

    /// Which directories of a walk are decided on.
    enum class Judgement : std::uint8_t
    {
        CreatedOnly, ///< Only one this call creates: an existing parent is the user's, not the cache's.
        Always,      ///< Whether it existed or not: the cache's own.
    };

    /// Opens the directory @p name beneath @p parent, creating it owner-only where it is missing, and
    /// decides on its handle as @p judgement says.
    [[nodiscard]] Task<std::expected<std::unique_ptr<IDescriptor>, StorageError>> openOwnDirectory(
        IDescriptor* parent, std::string name, std::string path, Judgement judgement)
    {
        auto opened =
            co_await parent->openAt(SymlinkPolicy::NoFollow, name, OpenFlags::Directory, DirectoryRights);
        auto created = false;
        if (!opened && opened.error().code == FsErrorCode::NoEntry)
        {
            auto const made = co_await parent->createDirectoryAt(name, core::fs::CreationAccess::OwnerOnly);
            // Exist: a concurrent opener made it first, so it is opened as one this call did not make.
            if (!made && made.error().code != FsErrorCode::Exist)
                co_return refuse(StorageErrorCode::Unavailable, std::move(path), made.error());
            created = made.has_value();
            opened =
                co_await parent->openAt(SymlinkPolicy::NoFollow, name, OpenFlags::Directory, DirectoryRights);
        }
        if (!opened)
        {
            auto const row =
                std::ranges::find(DirectoryOpenRefusals, opened.error().code, &OpenRefusal::code);
            co_return refuse(row == DirectoryOpenRefusals.end() ? StorageErrorCode::Unavailable : row->error,
                             std::move(path),
                             opened.error());
        }
        if (created || judgement == Judgement::Always)
        {
            if (auto checked = co_await checkDirectory(opened->get(), path); !checked)
                co_return std::unexpected { std::move(checked).error() };
        }
        co_return std::move(*opened);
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
    Require(std::ranges::all_of(path, isNativeName));
    return openBeneath(&base, std::move(path), &random, &clock);
}

Task<std::expected<std::unique_ptr<DirectoryCacheStorage>, StorageError>> DirectoryCacheStorage::openBeneath(
    core::fs::IDescriptor* base,
    std::vector<std::string> path,
    core::IRandom* random,
    core::platform::IWallClock const* clock)
{
    auto root = std::unique_ptr<IDescriptor> {};
    auto rootPath = std::string {};
    for (auto const& component: path)
    {
        rootPath = joined(rootPath, component);
        auto const judgement = &component == &path.back() ? Judgement::Always : Judgement::CreatedOnly;
        auto* const parent = root ? root.get() : base;
        auto opened = co_await openOwnDirectory(parent, component, rootPath, judgement);
        if (!opened)
            co_return std::unexpected { std::move(opened).error() };
        root = std::move(*opened);
    }

    auto directories = Directories {};
    for (auto const& row: StorageLayout)
    {
        auto opened = co_await openOwnDirectory(
            root.get(), std::string { row.name }, joined(rootPath, row.name), Judgement::Always);
        if (!opened)
            co_return std::unexpected { std::move(opened).error() };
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
    return joined(joined(_rootPath, storageDirectoryRowOf(directory).name), name);
}

StorageError DirectoryCacheStorage::refusalOf(StorageDirectory directory,
                                              std::string const& name,
                                              core::fs::FsError cause) const
{
    auto const contended = std::ranges::find(ContendedErrors, cause.code) != ContendedErrors.end();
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
    auto random =
        std::array<std::byte, storageDirectoryRowOf(StorageDirectory::Temporaries).hexDigits / 2> {};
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
    auto& temporaries = directory(StorageDirectory::Temporaries);
    auto stream = co_await temporaries.readDirectory();
    if (!stream)
        co_return std::unexpected { ioError(StorageDirectory::Temporaries, {}, stream.error()) };
    auto removed = std::uint32_t { 0 };
    while (true)
    {
        auto next = co_await (*stream)->next();
        if (!next && next.error().code == FsErrorCode::IllegalByteSequence)
            continue;
        if (!next)
            co_return std::unexpected { ioError(StorageDirectory::Temporaries, {}, next.error()) };
        if (!*next)
            break;
        auto const& name = (*next)->name;
        if (!isNameOf(storageDirectoryRowOf(StorageDirectory::Temporaries), name))
            continue;
        // Its age is read from its own handle, opened without following a link: what is removed is the
        // temporary that was judged stale. One that cannot be opened or read is left for a later sweep.
        auto opened = co_await temporaries.openAt(
            SymlinkPolicy::NoFollow, name, OpenFlags::None, DescriptorFlags::Read);
        if (!opened)
            continue;
        auto const stat = co_await (*opened)->stat();
        opened->reset();
        if (!stat || !stat->modified || !(*stat->modified < cutoff))
            continue;
        if (auto const unlinked = co_await temporaries.unlinkFileAt(name); unlinked)
            ++removed;
    }
    co_return removed;
}

} // namespace isoline::cache
