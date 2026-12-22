/* SPDX-License-Identifier: Apache-2.0 */
/*
 * cache.h: the ahead-of-time cache and serialized modules (plan P17a, D10).
 *
 * Compiled code is native code, so nothing here runs bytes the library did not seal itself under a key it
 * holds (docs/cache.md): a cache entry or a serialized module is verified under its key (HMAC-SHA256) before
 * any of it is decoded, and its code is checked against the engine and the module again before it loads. A
 * tampered, truncated, foreign-key or random entry is a miss, and such a serialized module is refused.
 *
 * Every function of the cache runs to its end on the calling thread: the library creates no thread for it
 * (spec section 9). One cache may be used from any number of threads; its operations are serialised inside.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <isoline/c/error.h>
#include <isoline/c/export.h>

/* After export.h, which gives wasm.h's WASM_API_EXTERN the C API's annotation. */
#include <wasm.h>

/**
 * What a cache has done since it was opened, written by isoline_cache_statistics().
 *
 * Size first: a caller sets struct_size to sizeof(isoline_cache_statistics_t) of the header it was built
 * with. The library accepts any struct_size from 16 (struct_size and hits) up to 4096; any other is
 * ISOLINE_ERROR_INVALID_ARGUMENT. It writes only the fields that fit whole in struct_size, so a caller built
 * against an older header, whose struct is smaller, gets the prefix it knows; bytes past the library's
 * fields, up to struct_size, are zeroed.
 */
typedef struct isoline_cache_statistics_t
{
    size_t struct_size;       /**< sizeof(isoline_cache_statistics_t), as the caller was built with it. */
    uint64_t hits;            /**< Lookups that found a verified entry. */
    uint64_t misses;          /**< Lookups that found none, for any reason. */
    uint64_t removed_corrupt; /**< Defective entries (torn, tampered, another key's) a lookup removed. */
    uint64_t evicted;         /**< Entries removed to keep the cache under its size. */
    uint64_t store_failures;  /**< Entries the storage refused to store: a statistic, never an error. */
} isoline_cache_statistics_t;

#if defined(__cplusplus)
extern "C"
{
#endif

    /** How a cache is opened: its directory and its sizes. Opaque. */
    typedef struct isoline_cache_options_t isoline_cache_options_t;

    /** An open cache: internally serialised, usable from any thread. Opaque. */
    typedef struct isoline_cache_t isoline_cache_t;

    /**
     * Makes cache options for the directory @p directory, @p directoryLength bytes of UTF-8 (not
     * NUL-terminated). The directory must be absolute. The cache keeps its key in `<directory>/key/` and its
     * entries in `<directory>/entries/`, apart, so that the entries can be shared with a sandbox that must
     * not read the key: grant `entries`, never the directory itself. Missing directories are created
     * owner-only.
     * @param outOptions Receives the options, owned by the caller.
     * @return NULL; INVALID_ARGUMENT for a NULL argument, bytes that are no UTF-8 path, or a relative path.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_cache_options_new(
        char const* directory, size_t directoryLength, isoline_cache_options_t** outOptions) ISOLINE_NOEXCEPT;

    /** Sets the entries' total past which the cache evicts the least recently used: 256 MiB by default. */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_cache_options_set_max_total_bytes(
        isoline_cache_options_t* options, uint64_t bytes) ISOLINE_NOEXCEPT;

    /**
     * Sets the largest entry the cache stores or reads: 64 MiB by default. A module whose entry would be
     * larger still loads; it is not cached.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_cache_options_set_max_entry_bytes(
        isoline_cache_options_t* options, uint64_t bytes) ISOLINE_NOEXCEPT;

    /** Deletes @p options; NULL is nothing to do. */
    ISOLINE_API void ISOLINE_CALL isoline_cache_options_delete(isoline_cache_options_t* options)
        ISOLINE_NOEXCEPT;

    /**
     * Opens the cache @p options describe: its key, created owner-only where missing, and its entries.
     * @param outCache Receives the cache, owned by the caller (isoline_cache_delete()).
     * @return NULL; INVALID_ARGUMENT for a NULL argument; CACHE_KEY when the key cannot be opened or created
     *         or is refused (its detail the reason: exposed to others, owned by another user, ...), or
     *         CACHE_STORAGE when the entries' directory cannot (its detail the reason); either with the
     *         path and the system's words as its cause (isoline_error_cause()).
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_cache_open(isoline_cache_options_t const* options,
                                                                 isoline_cache_t** outCache) ISOLINE_NOEXCEPT;

    /** Closes @p cache; NULL is nothing to do. Modules loaded through it stay valid. */
    ISOLINE_API void ISOLINE_CALL isoline_cache_delete(isoline_cache_t* cache) ISOLINE_NOEXCEPT;

    /**
     * Loads the module @p bytes, @p size of them, with @p engine through @p cache: an entry of this module
     * and this engine's identity, verified, is loaded without compiling; otherwise the module is compiled
     * once, sealed, loaded from what was sealed, and stored. An entry the storage refuses is counted
     * (store_failures), never an error. An engine other than the compiled one loads the module as
     * isoline_module_new() does, without the cache.
     * @param outModule Receives the module, owned by the caller.
     * @return NULL; or what isoline_module_new() refuses the module with; INVALID_ARGUMENT for a NULL
     *         argument; CACHE_STORAGE when the cache's operation made no progress.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_module_new_cached(wasm_engine_t* engine,
                                                                        isoline_cache_t* cache,
                                                                        uint8_t const* bytes,
                                                                        size_t size,
                                                                        wasm_module_t** outModule)
        ISOLINE_NOEXCEPT;

    /**
     * Reads what @p cache has done into @p outStatistics, whose struct_size the caller sets (see
     * isoline_cache_statistics_t).
     * @return NULL; INVALID_ARGUMENT for a NULL argument or a struct_size outside 16 to 4096.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_cache_statistics(
        isoline_cache_t const* cache, isoline_cache_statistics_t* outStatistics) ISOLINE_NOEXCEPT;

    /**
     * Serializes @p module: its compiled code, sealed under its engine's key (the engine options' cache key,
     * else a key the engine drew at random, which lives as long as the engine). wasm_module_serialize() does
     * the same, and gives an empty vector where this function reports an error.
     * @param outBytes Receives the bytes, owned by the caller (wasm_byte_vec_delete()).
     * @return NULL; PRECOMPILED_REFUSED for a module of an engine other than the compiled one (detail
     *         NotCompiledEngine); MODULE_TOO_LARGE when the object would exceed what a reader reads;
     *         INVALID_ARGUMENT for a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_module_serialize(wasm_module_t const* module, wasm_byte_vec_t* outBytes) ISOLINE_NOEXCEPT;

    /**
     * Loads a module @p engine serialized, or another engine of the same identity and key: @p bytes, @p size
     * of them, are verified under @p engine's key before any of them is decoded, and the module is validated
     * again. wasm_module_deserialize() does the same, and gives NULL where this function reports an error.
     * @param outModule Receives the module, owned by the caller.
     * @return NULL; OBJECT_REFUSED for bytes that are no object sealed under @p engine's key (its detail
     *         the reason: too large, truncated, another key's, tampered with, ...); PRECOMPILED_REFUSED for
     * an object of another engine identity or build, or code that fails its checks; INVALID_ARGUMENT for a
     * NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_module_deserialize(
        wasm_engine_t* engine, uint8_t const* bytes, size_t size, wasm_module_t** outModule) ISOLINE_NOEXCEPT;

#if defined(__cplusplus)
}
#endif
