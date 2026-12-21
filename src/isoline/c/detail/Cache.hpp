// SPDX-License-Identifier: Apache-2.0
//
// What cache.h's objects are, and the one path every cached or serialized module takes (plan P17a, D10):
// P8's cache over a directory storage, its key from loadOrCreateKey(), driven to its end on the calling
// thread (SynchronousDrive.hpp); and objects sealed under the engine's own key, whose bytes reach no load
// before they verify (docs/cache.md, rule 7).
#pragma once

#include <core/fs/Descriptor.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/c/detail/Engine.hpp>
#include <isoline/c/detail/Module.hpp>
#include <isoline/c/detail/SynchronousDrive.hpp>
#include <isoline/c/isoline.h>
#include <isoline/cache/Cache.hpp>
#include <isoline/cache/CacheStorage.hpp>
#include <isoline/cache/Envelope.hpp>

namespace isoline::c::detail
{

/// What compiles a module for the cache or for serialization: api::Engine::precompileWithProof(), or a test's
/// counting stand-in.
using Precompile = std::function<std::expected<api::PrecompiledModule, api::LoadError>(
    api::Engine const&, std::span<std::byte const>)>;

/// What loads a verified object: api::Engine::loadPrecompiled() without a proof, so the module is validated
/// again (docs/cache.md, check 8), or a test's counting stand-in.
using LoadVerified = std::function<std::expected<api::Module, api::LoadError>(api::Engine const&,
                                                                              cache::VerifiedObject const&)>;

/// api::Engine::precompileWithProof().
[[nodiscard]] auto precompileWithProof(api::Engine const& engine, std::span<std::byte const> bytes)
    -> std::expected<api::PrecompiledModule, api::LoadError>;

/// api::Engine::loadPrecompiled() of a verified object, with no proof.
[[nodiscard]] auto loadVerified(api::Engine const& engine, cache::VerifiedObject const& object)
    -> std::expected<api::Module, api::LoadError>;

/// Seals @p module's code under its engine's key.
/// @return The object's bytes; or PRECOMPILED_REFUSED (NotCompiledEngine) for a module of another engine,
///         MODULE_TOO_LARGE for an object no reader would read, owned by the caller. Throws std::bad_alloc.
[[nodiscard]] auto serializeModule(LoadedModule const& module,
                                   Precompile const& precompile = precompileWithProof)
    -> std::expected<std::vector<std::byte>, isoline_error_t*>;

/// Loads @p bytes, an object @p engine's key sealed: verified first, then loaded by @p load.
/// @return The module; or OBJECT_REFUSED (before any of the bytes is decoded), or what the load refuses
///         the object with, owned by the caller. Throws std::bad_alloc.
[[nodiscard]] auto deserializeModule(std::shared_ptr<EngineState const> const& engine,
                                     std::span<std::byte const> bytes,
                                     LoadVerified const& load = loadVerified)
    -> std::expected<SharedModule, isoline_error_t*>;

/// Loads @p bytes with @p engine through @p cache (P8's single path, M5): a verified entry is loaded;
/// otherwise the module is compiled by @p precompile once, sealed, loaded from what was sealed, and stored.
/// An engine other than the compiled one loads the module without the cache.
/// @return The module; or what the module is refused with, or CACHE_STORAGE where the cache's operation made
///         no progress, owned by the caller. Throws std::bad_alloc.
[[nodiscard]] auto loadCached(std::shared_ptr<EngineState const> const& engine,
                              isoline_cache_t& cache,
                              std::span<std::byte const> bytes,
                              Precompile const& precompile = precompileWithProof)
    -> std::expected<SharedModule, isoline_error_t*>;

} // namespace isoline::c::detail

/// How a cache is opened (cache.h).
struct isoline_cache_options_t
{
    std::filesystem::path directory;       ///< Absolute: the key and entries beneath.
    isoline::cache::CacheConfig config {}; ///< Its sizes.
};

/// An open cache: its storage and P8's cache over it, and the queue their coroutines run on, all reached
/// under its lock (D6). Destroyed in reverse member order after the lock is released; the queue, which the
/// file system closes descriptors on, goes last.
struct isoline_cache_t
{
    isoline_cache_t() = default;
    isoline_cache_t(isoline_cache_t const&) = delete;
    isoline_cache_t(isoline_cache_t&&) = delete;
    isoline_cache_t& operator=(isoline_cache_t const&) = delete;
    isoline_cache_t& operator=(isoline_cache_t&&) = delete;
    /// Ends the cache, the storage and the file system in that order, then runs the closes they queued.
    ~isoline_cache_t()
    {
        cache.reset();
        storage.reset();
        fileSystem.reset();
        queue.drain();
    }

    std::mutex lock;                                             ///< Held by every operation.
    isoline::c::detail::DriveQueue queue;                        ///< Where its coroutines run.
    std::unique_ptr<core::fs::IDescriptorFileSystem> fileSystem; ///< The descriptors its storage holds.
    std::unique_ptr<isoline::cache::ICacheStorage> storage;      ///< The entries' directory.
    std::unique_ptr<isoline::cache::Cache> cache;                ///< P8's cache over the storage.
};
