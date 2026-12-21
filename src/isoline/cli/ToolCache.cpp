// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/ToolCache.hpp>

#include <core/Utf8Path.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/FsError.hpp>
#include <core/fs/PathPolicy.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/cache/DirectoryCacheStorage.hpp>
#include <isoline/cache/KeyCustody.hpp>

namespace isoline::cli
{

namespace
{
    using CacheResult = std::expected<ToolCache, ToolCacheFailure>;

    /// The key, and where its directory lies, for the check that the cache directory keeps apart from it.
    struct OpenedKey
    {
        cache::MacKey key;                           ///< The key.
        std::unique_ptr<core::fs::IDescriptor> base; ///< The directory the key directory lies beneath.
        std::vector<std::string> directory;          ///< The key directory's components below base.
        std::filesystem::path baseDirectory;         ///< base's host path, for a message.
    };
    using KeyResult = std::expected<OpenedKey, ToolCacheFailure>;

    /// A cache directory the key directory is, or lies beneath, would hold the key beside the entries: anyone
    /// the cache directory is given to (a shared cache, a backup, a sandbox's grant) would reach the key too
    /// (P8 rule 3, key separation). One row per relation that is refused, with how the refusal says it; every
    /// other relation is kept apart. Decided on the open handles (IDescriptorFileSystem::relation()), so a
    /// link or a `..` on either path changes nothing.
    struct KeySeparationRow
    {
        core::fs::Relation relation; ///< How the cache directory relates to the key directory.
        std::string_view words;      ///< What the refusal says of it.
    };
    constexpr auto KeySeparationRows = std::array {
        KeySeparationRow { .relation = core::fs::Relation::Same, .words = "is the key directory" },
        KeySeparationRow { .relation = core::fs::Relation::FirstContainsSecond,
                           .words = "contains the key directory" },
    };

    /// Where a cache directory lies: the directory the system resolves, and the components below it that the
    /// storage creates and walks itself.
    struct CachePlace
    {
        std::filesystem::path base;    ///< Opened by the system's own path resolution.
        std::vector<std::string> path; ///< Below it, each a single name.
    };

    /// @param path A host path, as given or as built from a base and names below it.
    /// @return @p path as its user reads it: UTF-8, in the platform's own form throughout, so a path
    ///         joined below a base spelled with `/` names no two separators on Windows.
    [[nodiscard]] std::string displayPath(std::filesystem::path path)
    {
        return core::pathToUtf8(path.make_preferred());
    }

    /// @param error What is wrong.
    /// @param detail The path concerned and why.
    /// @return The failure.
    [[nodiscard]] std::unexpected<ToolCacheFailure> fail(ToolCacheError error, std::string detail)
    {
        return std::unexpected { ToolCacheFailure { .error = error, .detail = std::move(detail) } };
    }

    /// Where a `--cache-dir` @p directory lies: its parent, resolved by the system as the user's own, and its
    /// last name, which the storage creates owner-only or judges on its handle.
    /// @param directory The directory as given; a trailing separator is ignored. A relative one is taken
    ///        below @p workingDirectory.
    /// @param workingDirectory What a relative @p directory is resolved against; none if unknown.
    /// @return The place; or StorageUnavailable for a relative path without a working directory, or a path
    ///         whose last component is no single name (the root, `..`).
    [[nodiscard]] std::expected<CachePlace, ToolCacheFailure> placeOfCacheDirectory(
        std::filesystem::path const& directory, std::optional<std::filesystem::path> const& workingDirectory)
    {
        if (directory.is_relative() && !workingDirectory)
            return fail(ToolCacheError::StorageUnavailable,
                        std::format("{}: the working directory is unknown, so a relative cache directory "
                                    "cannot be resolved",
                                    displayPath(directory)));
        // Both forms are normalized alike, so `..` means the same spelled either way.
        auto const resolved =
            (directory.is_relative() ? *workingDirectory / directory : directory).lexically_normal();
        auto const named = resolved.has_filename() ? resolved : resolved.parent_path();
        auto name = core::pathToUtf8(named.filename());
        if (!named.is_absolute() || !cache::isSingleName(name, core::fs::nativePathPolicy()))
            return fail(ToolCacheError::StorageUnavailable,
                        std::format("{}: the cache directory is no absolute path ending in a name",
                                    displayPath(directory)));
        return CachePlace { .base = named.parent_path(), .path = { std::move(name) } };
    }

    /// The key and its directory, for openToolKey() and openToolCache(), on a pointer: a coroutine takes no
    /// reference.
    [[nodiscard]] core::async::Task<KeyResult> openKeyIn(ToolEnvironment* environment)
    {
        if (!environment->directories)
            co_return fail(ToolCacheError::NoUserDirectories, "no user directory for the key is known");
        auto const& directories = *environment->directories;
        auto location = co_await cache::openUserDirectory(
            environment->fileSystem, directories.keyBase, directories.keyPath);
        if (!location)
            co_return fail(ToolCacheError::KeyUnavailable, location.error().describe());
        auto key = co_await cache::loadOrCreateKey(*location->base,
                                                   location->keyDirectory,
                                                   environment->random,
                                                   environment->clock,
                                                   cache::KeyCustodyConfig {});
        if (!key)
            co_return fail(ToolCacheError::KeyUnavailable, key.error().describe());
        co_return OpenedKey { .key = std::move(*key),
                              .base = std::move(location->base),
                              .directory = std::move(location->keyDirectory),
                              .baseDirectory = std::move(location->baseDirectory) };
    }

    /// openToolKey(), on a pointer: a coroutine takes no reference.
    [[nodiscard]] core::async::Task<std::expected<cache::MacKey, ToolCacheFailure>> keyIn(
        ToolEnvironment* environment)
    {
        auto opened = co_await openKeyIn(environment);
        if (!opened)
            co_return std::unexpected { std::move(opened.error()) };
        co_return std::move(opened->key);
    }

    /// A directory a walk opened: its descriptor, or the base's where the walk had no component.
    struct OpenedDirectory
    {
        std::unique_ptr<core::fs::IDescriptor> owned; ///< The descriptor, where it is not the base.
        core::fs::IDescriptor const* handle;          ///< The directory: owned's, or the base's.
    };

    /// Opens the directory @p components name beneath @p base, without following a link and creating
    /// nothing.
    /// @p base is borrowed: it outlives the returned task and the result.
    /// @param base Where the walk starts.
    /// @param components Single names, outermost first.
    /// @return The directory; or why one on the way is not opened (NoEntry where one is missing).
    [[nodiscard]] core::async::Task<core::fs::FsResult<OpenedDirectory>> openExistingDirectory(
        core::fs::IDescriptor* base, std::vector<std::string> components)
    {
        auto opened = OpenedDirectory { .owned = nullptr, .handle = base };
        for (auto& name: components)
        {
            auto next = co_await (opened.owned ? *opened.owned : *base)
                            .openAt(core::fs::SymlinkPolicy::NoFollow,
                                    std::move(name),
                                    core::fs::OpenFlags::Directory,
                                    core::fs::DescriptorFlags::Read);
            if (!next)
                co_return std::unexpected { std::move(next.error()) };
            opened.owned = std::move(*next);
            opened.handle = opened.owned.get();
        }
        co_return std::move(opened);
    }

    /// Refuses a cache directory that is, or contains, the key directory (KeySeparationRows), on the open
    /// handles. A cache directory that is missing contains nothing, and one that cannot be opened is the
    /// storage's to refuse: neither is decided on here. Where the relation cannot be read (a file system
    /// that cannot tell, a rename during the walk), the cache is refused too: key separation fails closed.
    /// @p environment, @p cacheBase and @p key are borrowed: each outlives the returned task.
    /// @param environment Where the file system is.
    /// @param cacheBase The cache directory's deepest existing ancestor.
    /// @param cacheComponents The cache directory's components below @p cacheBase.
    /// @param cacheBaseDirectory @p cacheBase's host path, for a message.
    /// @param key The key and its directory.
    /// @return Nothing; or StorageUnavailable, naming the cache directory and why.
    [[nodiscard]] core::async::Task<std::expected<void, ToolCacheFailure>> checkKeySeparation(
        ToolEnvironment* environment,
        core::fs::IDescriptor* cacheBase,
        std::vector<std::string> cacheComponents,
        std::filesystem::path cacheBaseDirectory,
        OpenedKey const* key)
    {
        auto cacheDirectory = std::move(cacheBaseDirectory);
        for (auto const& name: cacheComponents)
            cacheDirectory /= name;
        auto keyDirectory = key->baseDirectory;
        for (auto const& name: key->directory)
            keyDirectory /= name;
        auto const cacheHandle = co_await openExistingDirectory(cacheBase, std::move(cacheComponents));
        if (!cacheHandle)
            co_return std::expected<void, ToolCacheFailure> {};
        auto relation = core::fs::FsResult<core::fs::Relation> {};
        if (auto const keyHandle = co_await openExistingDirectory(key->base.get(), key->directory); keyHandle)
            relation = co_await environment->fileSystem.relation(*cacheHandle->handle, *keyHandle->handle);
        else
            relation = std::unexpected { keyHandle.error() };
        if (!relation)
            co_return fail(
                ToolCacheError::StorageUnavailable,
                std::format("{}: cannot tell whether the cache directory holds the key directory: {}",
                            displayPath(cacheDirectory),
                            relation.error().toString()));
        auto const row = std::ranges::find(KeySeparationRows, *relation, &KeySeparationRow::relation);
        if (row != KeySeparationRows.end())
            co_return fail(
                ToolCacheError::StorageUnavailable,
                std::format("{}: the cache directory {} ({}): the key must stay apart from the entries",
                            displayPath(cacheDirectory),
                            row->words,
                            displayPath(keyDirectory)));
        co_return std::expected<void, ToolCacheFailure> {};
    }

    /// openToolKeyDirectory(), on a pointer: a coroutine takes no reference.
    [[nodiscard]] core::async::Task<std::expected<ToolKeyDirectory, ToolCacheFailure>> keyDirectoryIn(
        ToolEnvironment* environment)
    {
        auto key = co_await openKeyIn(environment);
        if (!key)
            co_return std::unexpected { std::move(key.error()) };
        auto path = key->baseDirectory;
        for (auto const& name: key->directory)
            path /= name;
        auto opened = co_await openExistingDirectory(key->base.get(), key->directory);
        if (!opened)
            co_return fail(ToolCacheError::KeyUnavailable,
                           std::format("{}: {}", displayPath(path), opened.error().toString()));
        auto const* const handle = opened->owned ? opened->owned.get() : key->base.get();
        co_return ToolKeyDirectory { .base = std::move(key->base),
                                     .owned = std::move(opened->owned),
                                     .handle = handle,
                                     .path = std::move(path) };
    }

    /// openToolCache(), on a pointer: a coroutine takes no reference.
    [[nodiscard]] core::async::Task<CacheResult> openCacheIn(ToolEnvironment* environment,
                                                             ToolCacheOptions options)
    {
        // The key first: without the key directory there is nothing to seal entries with, so not even a
        // `--cache-dir` is created then.
        auto key = co_await openKeyIn(environment);
        if (!key)
            co_return std::unexpected { std::move(key.error()) };
        auto place = options.cacheDirectory
                         ? placeOfCacheDirectory(*options.cacheDirectory, environment->workingDirectory)
                         : CachePlace { .base = environment->directories->cacheBase,
                                        .path = environment->directories->cachePath };
        if (!place)
            co_return std::unexpected { std::move(place.error()) };
        auto location = co_await cache::openUserDirectory(
            environment->fileSystem, std::move(place->base), std::move(place->path));
        if (!location)
            co_return fail(ToolCacheError::StorageUnavailable, location.error().describe());
        // Before the storage creates anything in it.
        if (auto separate = co_await checkKeySeparation(
                environment, location->base.get(), location->keyDirectory, location->baseDirectory, &*key);
            !separate)
            co_return std::unexpected { std::move(separate.error()) };
        auto storage = co_await cache::DirectoryCacheStorage::open(
            *location->base, std::move(location->keyDirectory), environment->random, environment->clock);
        if (!storage)
            co_return fail(
                ToolCacheError::StorageUnavailable,
                std::format("{}: {}", displayPath(location->baseDirectory), storage.error().describe()));
        auto opened = ToolCache { .storage = std::move(*storage), .cache = nullptr };
        opened.cache = std::make_unique<cache::Cache>(
            *opened.storage,
            std::move(key->key),
            environment->clock,
            cache::CacheConfig { .maxTotalBytes = options.maxTotalBytes, .object = options.object });
        co_return std::move(opened);
    }
} // namespace

std::expected<std::optional<ToolCacheOptions>, std::string> toolCacheOptionsFrom(
    VerbArguments const& arguments)
{
    if (arguments.isGiven(VerbOption::NoCache))
        return std::nullopt;
    auto options = ToolCacheOptions {};
    if (auto const& directory = arguments.option(VerbOption::CacheDirectory))
    {
        auto path = core::pathFromUtf8(*directory);
        if (directory->empty() || !path)
            return std::unexpected { std::format("the cache directory '{}' is no path (--cache-dir)",
                                                 *directory) };
        options.cacheDirectory = std::move(*path);
    }
    auto const text = arguments.value(VerbOption::CacheMaxBytes);
    auto const bytes = byteCountOf(text);
    if (!bytes)
        return std::unexpected { std::format("'{}' is no number of bytes (--cache-max-bytes)", text) };
    if (auto const least = rowOf(VerbOption::CacheMaxBytes).minimum; *bytes < least)
        return std::unexpected { std::format(
            "'{}' is below the least number of bytes, {} (--cache-max-bytes); --no-cache turns the cache off",
            text,
            least) };
    options.maxTotalBytes = *bytes;
    return options;
}

core::async::Task<std::expected<cache::MacKey, ToolCacheFailure>> openToolKey(ToolEnvironment& environment)
{
    return keyIn(&environment);
}

core::async::Task<std::expected<ToolKeyDirectory, ToolCacheFailure>> openToolKeyDirectory(
    ToolEnvironment& environment)
{
    return keyDirectoryIn(&environment);
}

core::async::Task<std::expected<ToolCache, ToolCacheFailure>> openToolCache(ToolEnvironment& environment,
                                                                            ToolCacheOptions options)
{
    return openCacheIn(&environment, std::move(options));
}

} // namespace isoline::cli
