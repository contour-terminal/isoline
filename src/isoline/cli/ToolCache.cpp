// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/ToolCache.hpp>

#include <core/Utf8Path.hpp>
#include <core/fs/PathPolicy.hpp>

#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <isoline/cache/DirectoryCacheStorage.hpp>
#include <isoline/cache/KeyCustody.hpp>

namespace isoline::cli
{

namespace
{
    using KeyResult = std::expected<cache::MacKey, ToolCacheFailure>;
    using CacheResult = std::expected<ToolCache, ToolCacheFailure>;

    /// Where a cache directory lies: the directory the system resolves, and the components below it that the
    /// storage creates and walks itself.
    struct CachePlace
    {
        std::filesystem::path base;    ///< Opened by the system's own path resolution.
        std::vector<std::string> path; ///< Below it, each a single name.
    };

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
    /// whose
    ///         last component is no
    ///         single name (the root, `..`).
    [[nodiscard]] std::expected<CachePlace, ToolCacheFailure> placeOfCacheDirectory(
        std::filesystem::path const& directory, std::optional<std::filesystem::path> const& workingDirectory)
    {
        if (directory.is_relative() && !workingDirectory)
            return fail(ToolCacheError::StorageUnavailable,
                        std::format("{}: the working directory is unknown, so a relative cache directory "
                                    "cannot be resolved",
                                    core::pathToUtf8(directory)));
        // Both forms are normalized alike, so `..` means the same spelled either way.
        auto const resolved =
            (directory.is_relative() ? *workingDirectory / directory : directory).lexically_normal();
        auto const named = resolved.has_filename() ? resolved : resolved.parent_path();
        auto name = core::pathToUtf8(named.filename());
        if (!named.is_absolute() || !cache::isSingleName(name, core::fs::nativePathPolicy()))
            return fail(ToolCacheError::StorageUnavailable,
                        std::format("{}: the cache directory is no absolute path ending in a name",
                                    core::pathToUtf8(directory)));
        return CachePlace { .base = named.parent_path(), .path = { std::move(name) } };
    }

    /// openToolKey(), on a pointer: a coroutine takes no reference.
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
                                                   std::move(location->keyDirectory),
                                                   environment->random,
                                                   environment->clock,
                                                   cache::KeyCustodyConfig {});
        if (!key)
            co_return fail(ToolCacheError::KeyUnavailable, key.error().describe());
        co_return std::move(*key);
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
        auto storage = co_await cache::DirectoryCacheStorage::open(
            *location->base, std::move(location->keyDirectory), environment->random, environment->clock);
        if (!storage)
            co_return fail(
                ToolCacheError::StorageUnavailable,
                std::format("{}: {}", core::pathToUtf8(location->baseDirectory), storage.error().describe()));
        auto opened = ToolCache { .storage = std::move(*storage), .cache = nullptr };
        opened.cache =
            std::make_unique<cache::Cache>(*opened.storage,
                                           std::move(*key),
                                           environment->clock,
                                           cache::CacheConfig { .maxTotalBytes = options.maxTotalBytes });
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
    return openKeyIn(&environment);
}

core::async::Task<std::expected<ToolCache, ToolCacheFailure>> openToolCache(ToolEnvironment& environment,
                                                                            ToolCacheOptions options)
{
    return openCacheIn(&environment, std::move(options));
}

} // namespace isoline::cli
