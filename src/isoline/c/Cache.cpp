// SPDX-License-Identifier: Apache-2.0
//
// cache.h: the per-directory AOT cache (plan P17a, D10). P8's cache over a DirectoryCacheStorage, its key
// from loadOrCreateKey(), every coroutine of it driven to its end on the calling thread under the cache's
// lock (D6), and the one path a cached module takes: lookup; on a hit the verified entry loads; on a miss the
// module is compiled once, sealed, loaded from what was sealed, and stored.
#include <isoline/c/detail/Cache.hpp>

#include <core/Random.hpp>
#include <core/Utf8Path.hpp>
#include <core/async/Task.hpp>
#include <core/fs/NativeFileSystem.hpp>
#include <core/platform/Clock.hpp>

#include <array>
#include <cstddef>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/ByteReader.hpp>
#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/c/detail/Module.hpp>
#include <isoline/c/isoline.h>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/DirectoryCacheStorage.hpp>
#include <isoline/cache/KeyCustody.hpp>

namespace isoline::c::detail
{

namespace
{
    /// The clock the cache's files are timed by: the system's.
    auto wallClock() noexcept -> core::platform::IWallClock const&
    {
        static auto const clock = core::platform::SystemWallClock {};
        return clock;
    }

    /// The directory beneath a cache's that holds its key, apart from its entries (cache.h).
    constexpr auto KeyDirectoryName = std::string_view { "key" };

    /// The directory beneath a cache's that holds its entries, the only one a sandbox may be granted.
    constexpr auto EntriesDirectoryName = std::string_view { "entries" };

    /// The error of a cache whose key cannot be had: CACHE_KEY, its detail the reason, the path and the
    /// system's words its cause.
    auto keyError(cache::KeyFailure const& failure) -> isoline_error_t*
    {
        auto* const error = newError(ISOLINE_ERROR_CACHE_KEY,
                                     detailOf(ISOLINE_ERROR_CACHE_KEY, failure.error),
                                     std::format("the cache's key {}", cache::reasonOf(failure.error)));
        return withCause(error, newError(ISOLINE_ERROR_CACHE_KEY, 0, failure.describe()));
    }

    /// The error of a cache whose entries' directory cannot be opened: CACHE_STORAGE, its detail the reason,
    /// the path and the system's words its cause.
    auto storageError(cache::StorageErrorCode code, std::string const& description) -> isoline_error_t*
    {
        auto* const error = newError(ISOLINE_ERROR_CACHE_STORAGE,
                                     detailOf(ISOLINE_ERROR_CACHE_STORAGE, code),
                                     std::format("the cache's entries {}", cache::reasonOf(code)));
        return withCause(error, newError(ISOLINE_ERROR_CACHE_STORAGE, 0, description));
    }

    /// What CACHE_STORAGE says of a drive that gave up, one row per DriveError in enumerator order.
    constexpr auto DriveErrorTexts = std::to_array<std::string_view>({
        "the cache's operation made no progress",
        "the cache's operation kept queueing work past its bound",
        "the cache is unusable: an earlier operation of it gave up",
    });
    static_assert(DriveErrorTexts.size() == std::to_underlying(DriveError::Poisoned) + 1U,
                  "one text per DriveError");

    /// The error of a drive that gave up, or was refused.
    auto driveError(DriveError error) noexcept -> isoline_error_t*
    {
        return newError(ISOLINE_ERROR_CACHE_STORAGE, 0, DriveErrorTexts[std::to_underlying(error)]);
    }

    using OpenResult = std::expected<void, isoline_error_t*>;

    /// Opens @p options' key and entries into @p cache, whose file system is made.
    /// @p cache and @p options are borrowed: each outlives the task.
    auto openIn(isoline_cache_t* cache, isoline_cache_options_t const* options)
        -> core::async::Task<OpenResult>
    {
        auto& random = core::systemRandom();
        auto keyPlace = co_await cache::openUserDirectory(
            *cache->fileSystem, options->directory, { std::string { KeyDirectoryName } });
        if (!keyPlace)
            co_return std::unexpected { keyError(keyPlace.error()) };
        auto key = co_await cache::loadOrCreateKey(
            *keyPlace->base, keyPlace->keyDirectory, random, wallClock(), cache::KeyCustodyConfig {});
        if (!key)
            co_return std::unexpected { keyError(key.error()) };
        auto entriesPlace = co_await cache::openUserDirectory(
            *cache->fileSystem, options->directory, { std::string { EntriesDirectoryName } });
        if (!entriesPlace)
            co_return std::unexpected { storageError(cache::StorageErrorCode::Unavailable,
                                                     entriesPlace.error().describe()) };
        auto storage = co_await cache::DirectoryCacheStorage::open(
            *entriesPlace->base, std::move(entriesPlace->keyDirectory), random, wallClock());
        if (!storage)
            co_return std::unexpected { storageError(storage.error().code, storage.error().describe()) };
        cache->storage = std::move(*storage);
        cache->cache =
            std::make_unique<cache::Cache>(*cache->storage, std::move(*key), wallClock(), options->config);
        co_return OpenResult {};
    }

    /// The statistics a C struct holds, one row per field after struct_size, in field order: what
    /// isoline_cache_statistics() writes, each field only where the caller's struct_size holds it whole.
    struct StatisticsRow
    {
        std::size_t offset;                                ///< The field's offset in the C struct.
        std::uint64_t cache::CacheStatistics::* statistic; ///< The statistic it holds.
    };

    constexpr auto StatisticsRows = std::to_array<StatisticsRow>({
        { offsetof(isoline_cache_statistics_t, hits), &cache::CacheStatistics::hits },
        { offsetof(isoline_cache_statistics_t, misses), &cache::CacheStatistics::misses },
        { offsetof(isoline_cache_statistics_t, removed_corrupt), &cache::CacheStatistics::removedCorrupt },
        { offsetof(isoline_cache_statistics_t, evicted), &cache::CacheStatistics::evicted },
        { offsetof(isoline_cache_statistics_t, store_failures), &cache::CacheStatistics::storeFailures },
    });
    static_assert((StatisticsRows.size() * sizeof(uint64_t)) + sizeof(size_t)
                      == sizeof(isoline_cache_statistics_t),
                  "one row per field of isoline_cache_statistics_t after struct_size");

    /// The least struct_size accepted: struct_size and the first field, hits.
    constexpr auto MinStatisticsSize = offsetof(isoline_cache_statistics_t, hits) + sizeof(uint64_t);

    /// The most bytes a cache directory's path may have: more than any system's longest path.
    constexpr auto MaxDirectoryBytes = std::size_t { 32'768 };

    /// The most bytes a caller's output struct may say it holds.
    constexpr auto MaxStructSize = std::size_t { 4096 };
} // namespace

auto precompileWithProof(api::Engine const& engine,
                         std::span<std::byte const> bytes,
                         std::span<runtime::ContextSlotImport const> contextSlots)
    -> std::expected<api::PrecompiledModule, api::LoadError>
{
    return engine.precompileWithProof(bytes, contextSlots);
}

auto loadCached(std::shared_ptr<EngineState const> const& engine,
                isoline_cache_t& cache,
                std::span<std::byte const> bytes,
                std::span<runtime::ContextSlotImport const> contextSlots,
                Precompile const& precompile) -> std::expected<SharedModule, isoline_error_t*>
{
    auto const& compiler = engine->engine;
    if (!keepsModuleBytes(*engine))
    {
        // No compiled code to keep: loaded as isoline_module_new() loads it.
        auto module =
            loadModule(compiler, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), contextSlots);
        if (!module)
            return std::unexpected { module.error() };
        return shareModule(*module, engine, bytes);
    }
    // The engine's limit before a byte is hashed: a size the caller lies about is never read.
    if (auto const limit = compiler.config().load.maxModuleBytes; bytes.size() > limit)
        return std::unexpected { makeError(api::ModuleTooLarge { .bytes = bytes.size(), .limit = limit }) };
    auto const identity = compiler.identity();
    auto const source =
        cache::CoreModuleSource { .moduleHash = cache::hashModule(bytes),
                                  .contextSlots = { contextSlots.begin(), contextSlots.end() } };
    auto found = [&] {
        auto const guard = std::scoped_lock { cache.lock };
        return driveCache(cache, cache.cache->lookup(cache.cache->keyFor(source, identity)));
    }();
    if (!found)
        return std::unexpected { driveError(found.error()) };
    if (auto const* const hit = std::get_if<cache::VerifiedObject>(&*found))
        // An entry the engine refuses (the key binds build, identity, module and list: a defect) is a miss.
        if (auto loaded = compiler.loadPrecompiled(*hit, {}, contextSlots); loaded)
            return shareModule(*loaded, engine, bytes);
    auto precompiled = precompile(compiler, bytes, contextSlots);
    if (!precompiled)
        return std::unexpected { makeError(precompiled.error()) };
    auto contents = cache::ObjectContents { .source = source,
                                            .identity = identity,
                                            .moduleBytes = bytes,
                                            .payload = std::move(precompiled->payload) };
    if (!cache.cache->canSeal(contents))
    {
        // An object past every reader's limit is no entry: compiled again, for this load alone.
        auto module =
            loadModule(compiler, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), contextSlots);
        if (!module)
            return std::unexpected { module.error() }; // uncovered(oversize-object-refused)
        return shareModule(*module, engine, bytes);
    }
    auto sealed = cache.cache->seal(std::move(contents));
    // Loaded before it is stored, so that only what the engine accepts is kept; the proof spares the load a
    // second validation of the module the precompile validated.
    auto loaded = compiler.loadPrecompiled(sealed, precompiled->proof, {}, contextSlots);
    if (!loaded)
        return std::unexpected { makeError(loaded.error()) }; // uncovered(load-refused-after-compile)
    // A store the storage refuses is a statistic (store_failures), never the load's failure; so is a store
    // that made no progress.
    {
        auto const guard = std::scoped_lock { cache.lock };
        std::ignore = driveCache(cache, cache.cache->store(std::move(sealed)));
    }
    return shareModule(*loaded, engine, bytes);
}

} // namespace isoline::c::detail

namespace detail = isoline::c::detail;

namespace
{

/// An INVALID_ARGUMENT error saying @p message.
auto invalid(std::string_view message) noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, message);
}

/// The immortal out-of-memory error.
auto outOfMemory() noexcept -> isoline_error_t*
{
    return detail::hostMemoryExhaustedError();
}

} // namespace

isoline_error_t* ISOLINE_CALL isoline_cache_options_new(char const* directory,
                                                        size_t directoryLength,
                                                        isoline_cache_options_t** outOptions) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (directory == nullptr || outOptions == nullptr)
                return invalid("isoline_cache_options_new: an argument is NULL");
            // Bounded by what a path can be before the bytes are copied: a lying length is refused unread.
            if (directoryLength == 0 || directoryLength > detail::MaxDirectoryBytes)
                return invalid("the cache directory is empty or longer than any path");
            auto const text = std::string_view { directory, directoryLength };
            // UTF-8 on every system (M9): POSIX would take any bytes, Windows' code page none of them.
            if (!isoline::binary::isValidUtf8(std::as_bytes(std::span { text })))
                return invalid("the cache directory is no absolute path in UTF-8");
            auto path = core::pathFromUtf8(text);
            if (!path || path->empty() || !path->is_absolute())
                return invalid("the cache directory is no absolute path in UTF-8");
            auto options = std::make_unique<isoline_cache_options_t>();
            options->directory = *std::move(path);
            *outOptions = options.release();
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_cache_options_set_max_total_bytes(isoline_cache_options_t* options,
                                                                        uint64_t bytes) noexcept
{
    if (options == nullptr)
        return invalid("isoline_cache_options_set_max_total_bytes: the options are NULL");
    options->config.maxTotalBytes = bytes;
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_cache_options_set_max_entry_bytes(isoline_cache_options_t* options,
                                                                        uint64_t bytes) noexcept
{
    if (options == nullptr)
        return invalid("isoline_cache_options_set_max_entry_bytes: the options are NULL");
    options->config.maxEntryBytes = bytes;
    return nullptr;
}

void ISOLINE_CALL isoline_cache_options_delete(isoline_cache_options_t* options) noexcept
{
    delete options;
}

isoline_error_t* ISOLINE_CALL isoline_cache_open(isoline_cache_options_t const* options,
                                                 isoline_cache_t** outCache) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (options == nullptr || outCache == nullptr)
                return invalid("isoline_cache_open: an argument is NULL");
            auto opened = std::make_unique<isoline_cache_t>();
            auto fileSystem = core::fs::makeNativeDescriptorFileSystem(
                opened->queue, opened->queue, detail::wallClock(), core::systemRandom());
            if (!fileSystem)
                return detail::storageError(
                    isoline::cache::StorageErrorCode::Unavailable,
                    fileSystem.error().toString()); // uncovered(no-native-file-system)
            opened->fileSystem = *std::move(fileSystem);
            auto const guard = std::scoped_lock { opened->lock };
            auto const result = detail::driveCache(*opened, detail::openIn(opened.get(), options));
            if (!result)
                return detail::driveError(result.error()); // uncovered(open-without-progress)
            if (!*result)
                return result->error();
            *outCache = opened.release();
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_cache_delete(isoline_cache_t* cache) noexcept
{
    delete cache;
}

isoline_error_t* ISOLINE_CALL isoline_module_new_cached(wasm_engine_t* engine,
                                                        isoline_cache_t* cache,
                                                        uint8_t const* bytes,
                                                        size_t size,
                                                        wasm_module_t** outModule) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (engine == nullptr || cache == nullptr || outModule == nullptr
                || (bytes == nullptr && size != 0))
                return invalid("isoline_module_new_cached: an argument is NULL");
            auto module = detail::loadCached(engine->state, *cache, detail::bytesOf(bytes, size), {});
            if (!module)
                return module.error();
            *outModule = std::make_unique<wasm_module_t>(*std::move(module)).release();
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_cache_statistics(isoline_cache_t const* cache,
                                                       isoline_cache_statistics_t* outStatistics) noexcept
{
    if (cache == nullptr || outStatistics == nullptr)
        return invalid("isoline_cache_statistics: an argument is NULL");
    auto const structSize = outStatistics->struct_size;
    if (structSize < detail::MinStatisticsSize || structSize > detail::MaxStructSize)
        return invalid("the isoline_cache_statistics_t's struct_size is below 16 or above 4096");
    auto const statistics = cache->cache->statistics();
    auto* const bytes = reinterpret_cast<unsigned char*>(outStatistics);
    for (auto const& row: detail::StatisticsRows)
        if (row.offset + sizeof(uint64_t) <= structSize)
        {
            auto const value = statistics.*row.statistic;
            std::memcpy(bytes + row.offset, &value, sizeof value);
        }
    // A later minor's fields, which this library does not know, read as zero.
    if (structSize > sizeof(isoline_cache_statistics_t))
        std::memset(
            bytes + sizeof(isoline_cache_statistics_t), 0, structSize - sizeof(isoline_cache_statistics_t));
    return nullptr;
}
