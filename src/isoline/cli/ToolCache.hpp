// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>

#include <charconv>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#include <isoline/cache/Cache.hpp>
#include <isoline/cache/CacheStorage.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/VerbArguments.hpp>

// The tool's per-user key and compiled-code cache (D6, D12, D14), opened on its environment.
namespace isoline::cli
{

/// The cache a verb uses: its storage and the cache over it. Destroyed in reverse member order, so the
/// cache, which borrows the storage, goes first.
struct ToolCache
{
    std::unique_ptr<cache::ICacheStorage> storage; ///< Where the entries lie.
    std::unique_ptr<cache::Cache> cache;           ///< The cache over @c storage.
};

/// Why the tool has no key or no cache.
enum class ToolCacheError : uint8_t
{
    NoUserDirectories,  ///< The environment names no user directories (ToolEnvironment::directories).
    KeyUnavailable,     ///< The key directory or the key cannot be opened or created.
    StorageUnavailable, ///< The cache directory cannot be opened or created, or is no path ending in a name.
};

/// Why the tool has no key or no cache, and the details for a diagnostic.
struct ToolCacheFailure
{
    ToolCacheError error; ///< What is wrong; no default, a failure names its cause.
    std::string detail;   ///< The path concerned and why, from the cache's own failure; never empty.
};

/// The number of bytes @p text spells: decimal digits and nothing else, as `--cache-max-bytes` takes it.
/// @param text The text.
/// @return The number; nothing for text that is empty, holds anything but digits, or exceeds 64 bits.
[[nodiscard]] constexpr std::optional<std::uint64_t> byteCountOf(std::string_view text) noexcept
{
    auto value = std::uint64_t { 0 };
    auto const* const begin = std::to_address(text.begin());
    auto const* const end = std::to_address(text.end());
    auto const [stop, error] = std::from_chars(begin, end, value);
    if (error != std::errc {} || stop != end)
        return std::nullopt;
    return value;
}

/// How the tool's cache is opened: from the `--cache-dir` and `--cache-max-bytes` rows (D14).
struct ToolCacheOptions
{
    /// Where the cache lies instead of the user's cache directory: a path whose last component
    /// is created owner-only where missing; a relative one is taken below the environment's working
    /// directory.
    std::optional<std::filesystem::path> cacheDirectory;
    /// The entries' total past which the cache evicts: the cache's own default.
    std::uint64_t maxTotalBytes = cache::CacheConfig {}.maxTotalBytes;
    /// The caps an entry is verified, and so sealed, under: those of every reader of objects.
    cache::ObjectLimits object = cache::CacheConfig {}.object;
};

static_assert(byteCountOf(rowOf(VerbOption::CacheMaxBytes).defaultValue) == ToolCacheOptions {}.maxTotalBytes,
              "the `--cache-max-bytes` row's default must spell the cache's own default");

static_assert(rowOf(VerbOption::CacheMaxBytes).minimum <= ToolCacheOptions {}.maxTotalBytes,
              "the `--cache-max-bytes` row's default must reach its own minimum");

/// The cache options a verb's command line gives: none for `--no-cache`, else `--cache-dir` and
/// `--cache-max-bytes`, or their defaults.
/// @param arguments The verb's command line.
/// @return The options, nothing under `--no-cache`; or a sentence saying which value is wrong.
[[nodiscard]] std::expected<std::optional<ToolCacheOptions>, std::string> toolCacheOptionsFrom(
    VerbArguments const& arguments);

/// Opens the per-user key (key directory), creating it owner-only where it is missing (D6).
/// @param environment The file system, randomness, clock and user directories it is opened with; borrowed,
///        it outlives the returned task.
/// @return The key; or NoUserDirectories, or KeyUnavailable with the path and the reason.
[[nodiscard]] core::async::Task<std::expected<cache::MacKey, ToolCacheFailure>> openToolKey(
    ToolEnvironment& environment);

/// The key directory, opened: what the WASI host's key-directory guard compares every grant with (P14a D9).
struct ToolKeyDirectory
{
    std::unique_ptr<core::fs::IDescriptor> base;  ///< The directory the key directory lies beneath.
    std::unique_ptr<core::fs::IDescriptor> owned; ///< The key directory, where it is not @c base itself.
    core::fs::IDescriptor const* handle;          ///< The key directory: @c owned's, or @c base's.
    std::filesystem::path path;                   ///< Its host path, for a message.
};

/// Opens the key directory, creating it and the key owner-only where missing (D6), so that it exists before
/// any grant is checked against it: under `--no-cache` too (P14a D9).
/// @param environment The file system, randomness, clock and user directories it is opened with; borrowed,
///        it outlives the returned task.
/// @return The directory; or NoUserDirectories, or KeyUnavailable with the path and the reason.
[[nodiscard]] core::async::Task<std::expected<ToolKeyDirectory, ToolCacheFailure>> openToolKeyDirectory(
    ToolEnvironment& environment);

/// Opens the per-user key (key directory) and the cache (cache directory, or @p options.cacheDirectory
/// when given), creating each owner-only where it is missing (D6, D12). The key always lies in the key
/// directory: a `--cache-dir` moves the entries, never the key that seals them.
/// @param environment The file system, randomness, clock and user directories they are opened with;
///        borrowed, it outlives the returned task and the clock and randomness the cache.
/// @param options Where the cache lies and how large it grows.
/// @return The cache; or why not: NoUserDirectories, KeyUnavailable, or StorageUnavailable.
[[nodiscard]] core::async::Task<std::expected<ToolCache, ToolCacheFailure>> openToolCache(
    ToolEnvironment& environment, ToolCacheOptions options);

} // namespace isoline::cli
