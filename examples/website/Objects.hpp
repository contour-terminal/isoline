// SPDX-License-Identifier: Apache-2.0
#pragma once

// What the cache's examples share (website/cache/embedding.md): the compiled engine, a guest, a key holder's
// key, sealing a guest's code into an object, and running the code of an object that verified.

#include <array>
#include <cstddef>
#include <cstdint>
#include <print>
#include <span>
#include <utility>
#include <vector>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/MacKey.hpp>

namespace website
{

/// The engine whose code an object holds: the compiled one, for this CPU.
/// @return The engine's configuration.
[[nodiscard]] inline isoline::api::EngineConfig compiledEngine()
{
    auto config = isoline::api::EngineConfig {};
    config.engine = isoline::api::ExecutionEngine::Compiled;
    config.features = isoline::api::compiledFeatures();
    config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
    return config;
}

/// The guest the examples seal: seven() returns 7.
/// @return Its bytes; the program ends when they do not compile.
[[nodiscard]] inline std::vector<std::byte> sevenGuest()
{
    auto wasm = isoline::text::compileText(R"((module (func (export "seven") (result i32) (i32.const 7))))",
                                           isoline::text::TextLimits {});
    if (!wasm)
        fail(isoline::text::specMessage(wasm.error()));
    return *std::move(wasm);
}

/// A key holder's key. Here it is made of one repeated byte; a real key holder draws it once from the
/// operating system (cache::MacKey::generate()) and keeps it where only it can read it.
/// @param fill The byte the key repeats.
/// @return The key.
[[nodiscard]] inline isoline::cache::MacKey keyOf(std::byte fill)
{
    auto secret = std::array<std::byte, isoline::cache::MacKey::Bytes> {};
    secret.fill(fill);
    auto key = isoline::cache::MacKey::fromBytes(secret);
    if (!key)
        fail("cannot make the key");
    return *std::move(key);
}

/// Compiles @p wasm on @p engine and seals the code under @p key.
/// @param engine The compiled engine.
/// @param key The key holder's key.
/// @param wasm The module.
/// @return The object's bytes, as an .isoline file or a cache entry holds them.
[[nodiscard]] inline std::vector<std::byte> seal(isoline::api::Engine const& engine,
                                                 isoline::cache::MacKey const& key,
                                                 std::span<std::byte const> wasm)
{
    namespace cache = isoline::cache;
    // --8<-- [start:seal]
    auto payload = engine.precompile(wasm); // the code and what describes it: nothing sealed, nothing run
    if (!payload)
        fail(isoline::api::describe(payload.error()));
    // The key holder's own inputs, never the compiler's word: the module's hash, the engine's identity.
    auto const object =
        cache::sealObject(key,
                          cache::ObjectContents {
                              .source = cache::CoreModuleSource { .moduleHash = cache::hashModule(wasm) },
                              .identity = engine.identity(),
                              .moduleBytes = wasm,
                              .payload = *std::move(payload),
                          });
    auto bytes = std::vector<std::byte>(object.bytes().begin(), object.bytes().end());
    // --8<-- [end:seal]
    return bytes;
}

/// Loads the code of @p object and calls its seven().
/// @param engine The compiled engine.
/// @param object An object that verified.
/// @return The program's exit status.
[[nodiscard]] inline int runSeven(isoline::api::Engine const& engine,
                                  isoline::cache::VerifiedObject const& object)
{
    // --8<-- [start:load]
    auto const module = engine.loadPrecompiled(object, {}); // re-checks the build, the identity and the code
    if (!module)
        fail(isoline::api::describe(module.error()));
    // --8<-- [end:load]
    auto memory = isoline::api::HeapMemoryAllocator {};
    auto const store = makeStore(engine, memory);
    auto const instance = start(*store, *module);
    auto const seven = instance.typed<std::int32_t()>("seven");
    if (!seven)
        fail("the guest exports no seven()");
    auto const result = seven->call(*store);
    if (!result)
        fail("seven() failed");
    std::println("seven() = {}", *result);
    return EXIT_SUCCESS;
}

} // namespace website
