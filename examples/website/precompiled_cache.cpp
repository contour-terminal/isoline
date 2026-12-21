// SPDX-License-Identifier: Apache-2.0
//
// Precompiled code through the cache (docs/embedding.md, "Precompiled code and the cache"): the first load of
// a module misses, compiles, loads and stores; the second finds the sealed object and compiles nothing. The
// storage here is in memory, and the key is fixed; a real key holder takes its key from KeyCustody and keeps
// its objects in a DirectoryCacheStorage.

#include <core/async/Task.hpp>
#include <core/net/PlatformLoop.hpp>
#include <core/platform/Clock.hpp>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <print>
#include <span>
#include <utility>
#include <variant>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/cache/Cache.hpp>
#include <isoline/cache/InMemoryCacheStorage.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using namespace isoline::api;
namespace cache = isoline::cache;

namespace
{

/// The key holder of a cache: it looks a module up, or compiles and stores it.
class KeyHolder
{
  public:
    /// @param engine The compiled engine.
    /// @param cache The cache.
    KeyHolder(Engine const& engine, cache::Cache& cache) noexcept: _engine { engine }, _cache { cache } {}

    /// Loads @p bytes through the cache.
    /// @param bytes The module.
    /// @return The module, or why it did not load.
    [[nodiscard]] core::async::Task<std::expected<Module, LoadError>> load(
        std::span<std::byte const> bytes) const
    {
        auto const& engine = _engine;
        auto& cache = _cache;
        // --8<-- [start:key-holder]
        // The key holder: look up, or compile and store.
        auto const identity = engine.identity(); // or api::identityOf(inputs), below
        auto const source = cache::CoreModuleSource { .moduleHash = cache::hashModule(bytes) };
        auto found = co_await cache.lookup(cache.keyFor(source, identity)); // VerifiedObject or Miss
        if (auto const* const hit = std::get_if<cache::VerifiedObject>(&found))
            if (auto module = engine.loadPrecompiled(*hit, {}); module)
                co_return std::move(*module);                 // no compile
        auto precompiled = engine.precompileWithProof(bytes); // code only, and the proof it validated `bytes`
        if (!precompiled)
            co_return std::unexpected { precompiled.error() };
        auto contents = cache::ObjectContents { .source = source,
                                                .identity = identity,
                                                .moduleBytes = bytes,
                                                .payload = std::move(precompiled->payload) };
        auto sealed = cache.seal(std::move(contents)); // the key holder's key, identity and module bytes
        // Load first, without validating again; store only an object the engine accepted.
        auto module = engine.loadPrecompiled(sealed, precompiled->proof, {});
        if (!module)
            co_return module;
        // Atomic; a failure is a value, not an exception, and costs only the cache.
        if (auto const stored = co_await cache.store(std::move(sealed)); !stored)
            std::println(stderr, "not cached: {}", stored.error().describe());
        co_return module;
        // --8<-- [end:key-holder]
    }

  private:
    Engine const& _engine; ///< The compiled engine.
    cache::Cache& _cache;  ///< The cache.
};

} // namespace

int main()
{
    auto config = EngineConfig {};
    config.engine = ExecutionEngine::Compiled;
    config.features = compiledFeatures();
    config.cpuFeatures = HostCpuFeatureProbe {}.features();
    auto const engine = Engine { config };
    auto const bytes = isoline::text::compileText(
        R"((module (func (export "seven") (result i32) (i32.const 7))))", isoline::text::TextLimits {});
    if (!bytes)
        website::fail(isoline::text::specMessage(bytes.error()));

    auto const clock = core::platform::SystemWallClock {};
    auto storage = cache::InMemoryCacheStorage { clock };
    auto const secret = std::array<std::byte, cache::MacKey::Bytes> { std::byte { 7 } };
    auto key = cache::MacKey::fromBytes(secret);
    if (!key)
        website::fail("cannot make the key");
    auto objects = cache::Cache { storage, std::move(*key), clock, cache::CacheConfig {} };
    auto const holder = KeyHolder { engine, objects };
    auto loop = core::net::PlatformLoop {};
    for (auto const* const run: { "first", "second" })
    {
        auto const module = loop.blockOn(holder.load(*bytes));
        if (!module)
            website::fail(describe(module.error()));
        auto const statistics = objects.statistics();
        std::println("{} load: {} hit, {} miss", run, statistics.hits, statistics.misses);
    }
    return EXIT_SUCCESS;
}
