// SPDX-License-Identifier: Apache-2.0
//
// Every row of the precondition table (detail/PreconditionRows.hpp), driven through the C API with the input
// that would violate its site's preconditions: the row's guard refuses it with the row's code, and no
// precondition of the C++ code is reached. A C++ binary linked against isoline_c_static, so the fail handler
// set here is the one the library's checks call; it names the precondition before the process aborts.
#include <core/Assert.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <print>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

#include <isoline/c/detail/ComponentValues.hpp>
#include <isoline/c/detail/PreconditionRows.hpp>
#include <isoline/c/isoline.h>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>

namespace
{

using isoline::c::detail::PreconditionRows;

auto codeOf(isoline_error_t* error) -> isoline_error_code_t
{
    auto const code = isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/// (module (func (export "f")) (memory (export "m") 1) (global (export "g") i32 (i32.const 7))
///         (table (export "t") 1 funcref) (tag (export "e") (param i32)))
constexpr auto Exports = std::to_array<uint8_t>({
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x02, 0x60, 0x00, 0x00, 0x60,
    0x01, 0x7f, 0x00, 0x03, 0x02, 0x01, 0x00, 0x04, 0x04, 0x01, 0x70, 0x00, 0x01, 0x05, 0x03,
    0x01, 0x00, 0x01, 0x0d, 0x03, 0x01, 0x00, 0x01, 0x06, 0x06, 0x01, 0x7f, 0x00, 0x41, 0x07,
    0x0b, 0x07, 0x15, 0x05, 0x01, 0x66, 0x00, 0x00, 0x01, 0x6d, 0x02, 0x00, 0x01, 0x67, 0x03,
    0x00, 0x01, 0x74, 0x01, 0x00, 0x01, 0x65, 0x04, 0x00, 0x0a, 0x04, 0x01, 0x02, 0x00, 0x0b,
});

/// (module (global (export "g") (mut i32) (i32.const 0)))
constexpr auto MutableGlobal = std::to_array<uint8_t>({
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x06, 0x06, 0x01, 0x7f,
    0x01, 0x41, 0x00, 0x0b, 0x07, 0x05, 0x01, 0x01, 0x67, 0x03, 0x00,
});

/// (module (func i32.add)): invalid, the operands are missing.
constexpr auto Invalid = std::to_array<uint8_t>({
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x04, 0x01, 0x60, 0x00,
    0x00, 0x03, 0x02, 0x01, 0x00, 0x0a, 0x05, 0x01, 0x03, 0x00, 0x6a, 0x0b,
});

/// (module (memory (export "m") 1 1 shared))
constexpr auto SharedMemory = std::to_array<uint8_t>({
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x05, 0x04, 0x01,
    0x03, 0x01, 0x01, 0x07, 0x05, 0x01, 0x01, 0x6d, 0x02, 0x00,
});

auto newModule(wasm_engine_t* engine, std::span<uint8_t const> bytes) -> wasm_module_t*
{
    auto* module = static_cast<wasm_module_t*>(nullptr);
    auto* const error = isoline_module_new(engine, bytes.data(), bytes.size(), &module);
    INFO((error == nullptr ? "" : isoline_error_message(error)));
    isoline_error_delete(error);
    REQUIRE(module != nullptr);
    return module;
}

auto instantiate(wasm_store_t* store, wasm_module_t const* module) -> wasm_instance_t*
{
    auto* instance = static_cast<wasm_instance_t*>(nullptr);
    REQUIRE(isoline_instance_new(store, module, nullptr, 0, &instance, nullptr) == nullptr);
    return instance;
}

auto nullaryType() -> wasm_functype_t*
{
    return wasm_functype_new_0_0();
}

/// An engine whose options fail their prerequisites: relaxed SIMD without SIMD.
auto unmetPrerequisite() -> isoline_error_code_t
{
    auto* options = static_cast<isoline_engine_options_t*>(nullptr);
    REQUIRE(isoline_engine_options_new(&options) == nullptr);
    REQUIRE(isoline_engine_options_set_feature(options, ISOLINE_FEATURE_SIMD, ISOLINE_FEATURE_DISABLED)
            == nullptr);
    REQUIRE(isoline_engine_options_set_feature(options, ISOLINE_FEATURE_RELAXED_SIMD, ISOLINE_FEATURE_ENABLED)
            == nullptr);
    auto* engine = static_cast<wasm_engine_t*>(nullptr);
    auto const code = codeOf(isoline_engine_new(options, &engine));
    CHECK(engine == nullptr);
    isoline_engine_options_delete(options);
    return code;
}

/// A module above the engine's byte limit.
auto moduleTooLarge() -> isoline_error_code_t
{
    auto* options = static_cast<isoline_engine_options_t*>(nullptr);
    REQUIRE(isoline_engine_options_new(&options) == nullptr);
    REQUIRE(isoline_engine_options_set_module_byte_limit(options, 8) == nullptr);
    auto* engine = static_cast<wasm_engine_t*>(nullptr);
    REQUIRE(isoline_engine_new(options, &engine) == nullptr);
    auto* module = static_cast<wasm_module_t*>(nullptr);
    auto const code = codeOf(isoline_module_new(engine, Exports.data(), Exports.size(), &module));
    CHECK(module == nullptr);
    wasm_engine_delete(engine);
    isoline_engine_options_delete(options);
    return code;
}

/// A module that does not validate, its error described.
auto invalidModule() -> isoline_error_code_t
{
    auto* engine = wasm_engine_new();
    auto* module = static_cast<wasm_module_t*>(nullptr);
    auto* error = isoline_module_new(engine, Invalid.data(), Invalid.size(), &module);
    CHECK(isoline_error_message_length(error) > 0);
    wasm_engine_delete(engine);
    return codeOf(error);
}

/// What a definition inside a running call into its store gives: the code of each family, NULL as the code a
/// wasm.h function cannot say.
struct Reentry
{
    isoline_error_code_t define = 0;
    isoline_error_code_t defineGlobal = 0;
    isoline_error_code_t defineMemory = 0;
    isoline_error_code_t defineTable = 0;
    isoline_error_code_t instantiate = 0;
    isoline_error_code_t callerMemory = 0;
};

struct ReentryContext
{
    wasm_store_t* store = nullptr;
    wasm_module_t* module = nullptr;
    Reentry seen;
};

auto ISOLINE_CALL defineInside(void* context,
                               isoline_caller_t* caller,
                               isoline_val_t const* /*arguments*/,
                               size_t /*argumentCount*/,
                               isoline_val_t* /*results*/,
                               size_t /*resultCount*/) -> wasm_trap_t*
{
    auto& reentry = *static_cast<ReentryContext*>(context);
    auto* const type = nullaryType();
    auto* func = static_cast<wasm_func_t*>(nullptr);
    reentry.seen.define =
        codeOf(isoline_func_new(reentry.store, type, &defineInside, context, nullptr, &func));
    wasm_functype_delete(type);
    auto* const globalType = wasm_globaltype_new(wasm_valtype_new_i32(), WASM_CONST);
    auto value = isoline_val_t {};
    value.kind = WASM_I32;
    auto* global = static_cast<wasm_global_t*>(nullptr);
    reentry.seen.defineGlobal = codeOf(isoline_global_new(reentry.store, globalType, &value, &global));
    wasm_globaltype_delete(globalType);
    auto const limits = wasm_limits_t { .min = 1, .max = 1 };
    auto* const memoryType = wasm_memorytype_new(&limits);
    auto* const memory = wasm_memory_new(reentry.store, memoryType);
    reentry.seen.defineMemory = memory == nullptr ? ISOLINE_ERROR_REENTRANT_CALL : 0;
    wasm_memory_delete(memory);
    wasm_memorytype_delete(memoryType);
    auto* const tableType = wasm_tabletype_new(wasm_valtype_new_funcref(), &limits);
    auto* const table = wasm_table_new(reentry.store, tableType, nullptr);
    reentry.seen.defineTable = table == nullptr ? ISOLINE_ERROR_REENTRANT_CALL : 0;
    wasm_table_delete(table);
    wasm_tabletype_delete(tableType);
    auto* instance = static_cast<wasm_instance_t*>(nullptr);
    reentry.seen.instantiate =
        codeOf(isoline_instance_new(reentry.store, reentry.module, nullptr, 0, &instance, nullptr));
    // Called from the host, not from an instance: the caller has no memory to give.
    auto* data = static_cast<uint8_t*>(nullptr);
    auto size = std::size_t { 0 };
    reentry.seen.callerMemory = codeOf(isoline_caller_memory(caller, 0, &data, &size));
    return nullptr;
}

auto reentry() -> Reentry
{
    auto* engine = wasm_engine_new();
    auto* store = wasm_store_new(engine);
    auto context = ReentryContext { .store = store, .module = newModule(engine, Exports), .seen = {} };
    auto* const type = nullaryType();
    auto* func = static_cast<wasm_func_t*>(nullptr);
    REQUIRE(isoline_func_new(store, type, &defineInside, &context, nullptr, &func) == nullptr);
    wasm_functype_delete(type);
    auto* trap = static_cast<wasm_trap_t*>(nullptr);
    REQUIRE(isoline_func_call(func, nullptr, 0, nullptr, 0, &trap) == nullptr);
    CHECK(trap == nullptr);
    wasm_func_delete(func);
    wasm_module_delete(context.module);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
    return context.seen;
}

/// Every store-bound handle used after its store was deleted: each isoline_ function says STORE_DELETED, each
/// wasm.h function gives what it gives for nothing. Gives STORE_DELETED when every one refused.
auto afterStoreDelete() -> isoline_error_code_t
{
    auto* engine = wasm_engine_new();
    auto* store = wasm_store_new(engine);
    auto* module = newModule(engine, Exports);
    auto* instance = instantiate(store, module);
    auto exports = wasm_extern_vec_t {};
    wasm_instance_exports(instance, &exports);
    REQUIRE(exports.size == 5);
    auto* i31 = static_cast<wasm_ref_t*>(nullptr);
    REQUIRE(isoline_ref_i31_new(store, 5, &i31) == nullptr);
    auto* const func = wasm_extern_as_func(exports.data[0]);
    auto* const memory = wasm_extern_as_memory(exports.data[1]);
    auto* const global = wasm_extern_as_global(exports.data[2]);
    auto* const table = wasm_extern_as_table(exports.data[3]);
    auto* const tag = isoline_extern_as_tag(exports.data[4]);
    wasm_store_delete(store);

    auto refused = true;
    auto const expect = [&](bool held) {
        refused = refused && held;
    };
    auto const storeDeleted = [](isoline_error_t* error) {
        return codeOf(error) == ISOLINE_ERROR_STORE_DELETED;
    };
    auto* trap = static_cast<wasm_trap_t*>(nullptr);
    expect(storeDeleted(isoline_func_call(func, nullptr, 0, nullptr, 0, &trap)) && trap == nullptr);
    expect(wasm_func_param_arity(func) == 0);
    for (auto* const value: std::span { exports.data, exports.size })
        expect(wasm_extern_type(value) == nullptr);
    auto again = wasm_extern_vec_t {};
    wasm_instance_exports(instance, &again);
    expect(again.size == 0);
    wasm_extern_vec_delete(&again);
    auto pages = uint64_t { 0 };
    expect(storeDeleted(isoline_memory_size_pages(memory, &pages)));
    expect(storeDeleted(isoline_memory_grow(memory, 1, &pages)));
    expect(wasm_memory_data(memory) == nullptr);
    expect(wasm_memory_data_size(memory) == 0);
    expect(wasm_memory_size(memory) == 0);
    auto value = isoline_val_t {};
    expect(storeDeleted(isoline_global_get(global, &value)));
    value.kind = WASM_I32;
    expect(storeDeleted(isoline_global_set(global, &value)));
    auto elements = uint64_t { 0 };
    expect(storeDeleted(isoline_table_size(table, &elements)));
    expect(storeDeleted(isoline_table_grow(table, 1, nullptr, &elements)));
    expect(wasm_table_get(table, 0) == nullptr);
    expect(!wasm_table_set(table, 0, nullptr));
    expect(isoline_tag_type(tag) == nullptr);
    // Compared by value, or refused: never a precondition.
    static_cast<void>(wasm_ref_same(i31, i31));
    wasm_ref_delete(i31);
    wasm_extern_vec_delete(&exports);
    wasm_instance_delete(instance);
    wasm_module_delete(module);
    wasm_engine_delete(engine);
    return refused ? ISOLINE_ERROR_STORE_DELETED : 0;
}

/// A C value of another kind than the global's type.
auto valueOfAnotherKind() -> isoline_error_code_t
{
    auto* engine = wasm_engine_new();
    auto* store = wasm_store_new(engine);
    auto* module = newModule(engine, MutableGlobal);
    auto* instance = instantiate(store, module);
    auto exports = wasm_extern_vec_t {};
    wasm_instance_exports(instance, &exports);
    REQUIRE(exports.size == 1);
    auto value = isoline_val_t {};
    value.kind = WASM_FUNCREF;
    value.of.ref = nullptr;
    auto const code = codeOf(isoline_global_set(wasm_extern_as_global(exports.data[0]), &value));
    wasm_extern_vec_delete(&exports);
    wasm_instance_delete(instance);
    wasm_module_delete(module);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
    return code;
}

int finalized = 0;

auto ISOLINE_CALL countFinalized(void* /*data*/) -> void
{
    ++finalized;
}

auto ISOLINE_CALL deleteStoreInside(void* context,
                                    isoline_caller_t* /*caller*/,
                                    isoline_val_t const* /*arguments*/,
                                    size_t /*argumentCount*/,
                                    isoline_val_t* /*results*/,
                                    size_t /*resultCount*/) -> wasm_trap_t*
{
    wasm_store_delete(static_cast<wasm_store_t*>(context));
    return nullptr;
}

/// Every owner ended in every order the C API allows: engines before their stores and modules, a store inside
/// its own call, a thread's preparation on another thread, foreign objects and host info finalized once, on
/// every engine the host has. Gives 0: an ordering kept, nothing refused.
auto teardowns() -> isoline_error_code_t
{
    finalized = 0;
    for (auto const engineKind:
         std::to_array<isoline_execution_engine_t>({ ISOLINE_EXECUTION_ENGINE_REFERENCE,
                                                     ISOLINE_EXECUTION_ENGINE_INTERPRETER,
                                                     ISOLINE_EXECUTION_ENGINE_COMPILED }))
    {
        if (auto* const unavailable = isoline_engine_availability(engineKind))
        {
            isoline_error_delete(unavailable);
            continue;
        }
        auto* options = static_cast<isoline_engine_options_t*>(nullptr);
        REQUIRE(isoline_engine_options_new(&options) == nullptr);
        REQUIRE(isoline_engine_options_set_engine(options, engineKind) == nullptr);
        REQUIRE(isoline_engine_options_set_feature(options, ISOLINE_FEATURE_THREADS, ISOLINE_FEATURE_ENABLED)
                == nullptr);
        auto* engine = static_cast<wasm_engine_t*>(nullptr);
        REQUIRE(isoline_engine_new(options, &engine) == nullptr);
        isoline_engine_options_delete(options);

        // A thread's preparation, ended on another thread.
        auto* preparation = static_cast<isoline_thread_preparation_t*>(nullptr);
        REQUIRE(isoline_engine_prepare_thread(engine, &preparation) == nullptr);
        std::thread { [preparation] { isoline_thread_preparation_delete(preparation); } }.join();

        auto* store = wasm_store_new(engine);
        auto* module = newModule(engine, Exports);
        auto* shared = newModule(engine, SharedMemory);
        auto* instance = instantiate(store, module);
        auto* sharedInstance = instantiate(store, shared);
        auto* foreign = wasm_foreign_new(store);
        wasm_foreign_set_host_info_with_finalizer(foreign, &finalized, &countFinalized);
        auto* i31 = static_cast<wasm_ref_t*>(nullptr);
        REQUIRE(isoline_ref_i31_new(store, 7, &i31) == nullptr);

        // The engine first, then the store with everything in it, then the handles after their store.
        wasm_engine_delete(engine);
        wasm_store_delete(store);
        wasm_ref_delete(i31);
        wasm_foreign_delete(foreign);
        wasm_instance_delete(sharedInstance);
        wasm_instance_delete(instance);
        wasm_module_delete(shared);
        wasm_module_delete(module);
    }
    CHECK(finalized >= 1);

    // A store deleted inside its own call lives until the call returns.
    auto* engine = wasm_engine_new();
    auto* store = wasm_store_new(engine);
    auto* const type = nullaryType();
    auto* func = static_cast<wasm_func_t*>(nullptr);
    REQUIRE(isoline_func_new(store, type, &deleteStoreInside, store, nullptr, &func) == nullptr);
    wasm_functype_delete(type);
    auto* trap = static_cast<wasm_trap_t*>(nullptr);
    CHECK(isoline_func_call(func, nullptr, 0, nullptr, 0, &trap) == nullptr);
    wasm_func_delete(func);
    wasm_engine_delete(engine);
    return 0;
}

/// The re-entry scenario, read for one family each.
auto reentryDefine() -> isoline_error_code_t
{
    return reentry().define;
}
auto reentryDefineGlobal() -> isoline_error_code_t
{
    return reentry().defineGlobal;
}
auto reentryDefineMemory() -> isoline_error_code_t
{
    return reentry().defineMemory;
}
auto reentryDefineTable() -> isoline_error_code_t
{
    return reentry().defineTable;
}
auto reentryInstantiate() -> isoline_error_code_t
{
    return reentry().instantiate;
}
auto reentryCallerMemory() -> isoline_error_code_t
{
    return reentry().callerMemory;
}

/// The engine the cache's scenarios run on: the compiled one where the host runs it, whose path through the
/// cache compiles, seals and verifies; the interpreter elsewhere, which loads past the cache.
auto cacheEngine() -> wasm_engine_t*
{
    auto* options = static_cast<isoline_engine_options_t*>(nullptr);
    REQUIRE(isoline_engine_options_new(&options) == nullptr);
    auto const compiled = codeOf(isoline_engine_availability(ISOLINE_EXECUTION_ENGINE_COMPILED)) == 0;
    // The C enumerators have the enum's type; the API takes its uint8_t typedef.
    auto const engineKind = compiled ? isoline_execution_engine_t { ISOLINE_EXECUTION_ENGINE_COMPILED }
                                     : isoline_execution_engine_t { ISOLINE_EXECUTION_ENGINE_INTERPRETER };
    REQUIRE(isoline_engine_options_set_engine(options, engineKind) == nullptr);
    auto* engine = static_cast<wasm_engine_t*>(nullptr);
    REQUIRE(isoline_engine_new(options, &engine) == nullptr);
    isoline_engine_options_delete(options);
    return engine;
}

/// A cache in a directory of its own beneath the system's temporary one, removed with its directory.
struct ScratchCache
{
    std::filesystem::path directory = std::filesystem::temp_directory_path()
                                      / ("isoline-preconditions-" + std::to_string(std::random_device {}()));
    isoline_cache_t* cache = nullptr;

    ScratchCache()
    {
        auto const text = directory.u8string();
        auto* options = static_cast<isoline_cache_options_t*>(nullptr);
        REQUIRE(isoline_cache_options_new(reinterpret_cast<char const*>(text.data()), text.size(), &options)
                == nullptr);
        REQUIRE(isoline_cache_open(options, &cache) == nullptr);
        isoline_cache_options_delete(options);
    }
    ScratchCache(ScratchCache const&) = delete;
    ScratchCache(ScratchCache&&) = delete;
    ScratchCache& operator=(ScratchCache const&) = delete;
    ScratchCache& operator=(ScratchCache&&) = delete;
    ~ScratchCache()
    {
        isoline_cache_delete(cache);
        auto error = std::error_code {};
        std::filesystem::remove_all(directory, error);
    }
};

/// A cached module whose size lies, past the engine's module byte limit: refused before a byte is hashed or
/// compiled.
auto cachedModuleTooLarge() -> isoline_error_code_t
{
    auto const scratch = ScratchCache {};
    auto* const engine = cacheEngine();
    auto* module = static_cast<wasm_module_t*>(nullptr);
    auto const code = codeOf(
        isoline_module_new_cached(engine, scratch.cache, Exports.data(), std::size_t { 3 } << 30, &module));
    CHECK(module == nullptr);
    wasm_engine_delete(engine);
    return code;
}

/// Bytes no key of the engine's sealed, given to be loaded as compiled code: refused before they are decoded.
auto foreignObject() -> isoline_error_code_t
{
    auto* const engine = cacheEngine();
    auto* module = static_cast<wasm_module_t*>(nullptr);
    auto const code = codeOf(isoline_module_deserialize(engine, Exports.data(), Exports.size(), &module));
    CHECK(module == nullptr);
    wasm_engine_delete(engine);
    return code;
}

/// A cache directory that is no absolute path: refused before anything of it is opened.
auto relativeCacheDirectory() -> isoline_error_code_t
{
    auto* options = static_cast<isoline_cache_options_t*>(nullptr);
    auto const code = codeOf(isoline_cache_options_new("cache", 5, &options));
    CHECK(options == nullptr);
    return code;
}

/// The cache's whole path, in the order the C layer keeps: opened (its key made, its entries' directory), a
/// miss compiled, sealed, loaded and stored, a hit loaded, a module serialized and loaded again, the cache
/// closed with the queue drained. Gives 0: an ordering kept, nothing refused.
auto cacheOrderings() -> isoline_error_code_t
{
    auto failures = 0;
    {
        auto const scratch = ScratchCache {};
        auto* const engine = cacheEngine();
        for ([[maybe_unused]] auto const round: { 0, 1 })
        {
            auto* module = static_cast<wasm_module_t*>(nullptr);
            failures += codeOf(isoline_module_new_cached(
                            engine, scratch.cache, Exports.data(), Exports.size(), &module))
                        != 0;
            auto serialized = wasm_byte_vec_t WASM_EMPTY_VEC;
            wasm_module_serialize(module, &serialized);
            auto* const store = wasm_store_new(engine);
            auto* const loaded = wasm_module_deserialize(store, &serialized);
            failures += serialized.size != 0 && loaded == nullptr;
            wasm_module_delete(loaded);
            wasm_store_delete(store);
            wasm_byte_vec_delete(&serialized);
            wasm_module_delete(module);
        }
        wasm_engine_delete(engine);
    }
    return failures == 0 ? 0 : ISOLINE_ERROR_CACHE_STORAGE;
}

/// An engine of the embedder's key, which isoline_engine_options_set_cache_key() holds to 32 bytes: a key of
/// another size refused, one of 32 made into an engine. Gives 0 when both hold.
auto keyedEngine() -> isoline_error_code_t
{
    auto* options = static_cast<isoline_engine_options_t*>(nullptr);
    REQUIRE(isoline_engine_options_new(&options) == nullptr);
    auto const key = std::array<uint8_t, 33> {};
    auto const refused = codeOf(isoline_engine_options_set_cache_key(options, key.data(), 33));
    auto const taken = codeOf(isoline_engine_options_set_cache_key(options, key.data(), 32));
    auto* engine = static_cast<wasm_engine_t*>(nullptr);
    auto const made = codeOf(isoline_engine_new(options, &engine));
    wasm_engine_delete(engine);
    isoline_engine_options_delete(options);
    return refused == ISOLINE_ERROR_INVALID_ARGUMENT && taken == 0 && made == 0
               ? 0
               : ISOLINE_ERROR_INVALID_ARGUMENT;
}

/// A component's size past the component byte cap, over a buffer of one byte: refused before a byte is read.
auto componentTooLarge() -> isoline_error_code_t
{
    static constexpr auto One = std::to_array<uint8_t>({ 0 });
    auto* const engine = wasm_engine_new();
    auto* component = static_cast<isoline_component_t*>(nullptr);
    auto const code =
        codeOf(isoline_component_new(engine, nullptr, One.data(), std::size_t { 3 } << 30U, &component));
    isoline_component_delete(component);
    wasm_engine_delete(engine);
    return code;
}

/// A component that decodes and is invalid: it exports a function it does not have.
auto invalidComponent() -> isoline_error_code_t
{
    static constexpr auto Bytes = std::to_array<uint8_t>({
        0x00,
        0x61,
        0x73,
        0x6d,
        0x0d,
        0x00,
        0x01,
        0x00, // the preamble
        0x0b,
        0x07,
        0x01,
        0x00,
        0x01,
        0x66,
        0x01,
        0x00,
        0x00, // (export "f" (func 0))
    });
    auto* const engine = wasm_engine_new();
    auto* component = static_cast<isoline_component_t*>(nullptr);
    auto const code = codeOf(isoline_component_new(engine, nullptr, Bytes.data(), Bytes.size(), &component));
    isoline_component_delete(component);
    wasm_engine_delete(engine);
    return code;
}

/// A u32's component values, and a builder of one spent by its finish.
struct ComponentValueRig
{
    isoline::component::types::TypeArena arena { isoline::component::ComponentLimits {} };
    std::unique_ptr<isoline_component_value_builder_t> builder;
    isoline_component_values_t* values = nullptr;

    ComponentValueRig()
    {
        auto const roots = std::to_array({ arena.primitive(isoline::component::types::ValueKind::U32) });
        builder = isoline::c::detail::newValueBuilder(
            nullptr,
            arena,
            roots,
            std::make_shared<isoline::component::canonical::LiveBytesBudget>(1U << 20U),
            0);
        isoline_error_delete(isoline_component_value_builder_scalar(builder.get(), 7));
        isoline_error_delete(isoline_component_value_builder_finish(builder.get(), &values));
    }
    ComponentValueRig(ComponentValueRig const&) = delete;
    ComponentValueRig(ComponentValueRig&&) = delete;
    ComponentValueRig& operator=(ComponentValueRig const&) = delete;
    ComponentValueRig& operator=(ComponentValueRig&&) = delete;
    ~ComponentValueRig() { isoline_component_values_delete(values); }
};

/// Every step of a spent builder: INVALID_ARGUMENT, each, never the builder's precondition.
auto spentValueBuilder() -> isoline_error_code_t
{
    auto const rig = ComponentValueRig {};
    auto* const builder = rig.builder.get();
    auto* again = static_cast<isoline_component_values_t*>(nullptr);
    auto const codes =
        std::to_array({ codeOf(isoline_component_value_builder_scalar(builder, 1)),
                        codeOf(isoline_component_value_builder_string(builder, "x", 1)),
                        codeOf(isoline_component_value_builder_begin(builder, 1)),
                        codeOf(isoline_component_value_builder_end(builder)),
                        codeOf(isoline_component_value_builder_resource(builder, 0, 0)),
                        codeOf(isoline_component_value_builder_stream(
                            builder,
                            [](void*,
                               isoline_stream_destination_t*,
                               isoline_stream_finish_t,
                               isoline_stream_waker_t const*,
                               isoline_stream_progress_t*) -> isoline_error_t* { return nullptr; },
                            nullptr,
                            nullptr)),
                        codeOf(isoline_component_value_builder_finish(builder, &again)) });
    return std::ranges::all_of(codes, [](auto code) { return code == ISOLINE_ERROR_INVALID_ARGUMENT; })
               ? ISOLINE_ERROR_INVALID_ARGUMENT
               : 0;
}

/// A root past the values.
auto valueRootPastEnd() -> isoline_error_code_t
{
    auto const rig = ComponentValueRig {};
    auto root = isoline_component_value_t {};
    return codeOf(isoline_component_values_root(rig.values, 1, &root));
}

/// A u32 read as a string and as a handle: INVALID_ARGUMENT, each; every other reader of another kind reads
/// 0.
auto componentValueOfAnotherKind() -> isoline_error_code_t
{
    auto const rig = ComponentValueRig {};
    auto const root = isoline_component_value_t {};
    auto text = wasm_byte_vec_t {};
    auto type = uint32_t { 0 };
    auto representation = uint64_t { 0 };
    auto const string = codeOf(isoline_component_value_string_utf8(rig.values, root, &text));
    auto const handle = codeOf(isoline_component_value_resource(rig.values, root, &type, &representation));
    auto const stream = codeOf(isoline_component_value_stream_consume(
        rig.values,
        root,
        [](void*,
           isoline_stream_source_t*,
           isoline_stream_finish_t,
           isoline_stream_waker_t const*,
           isoline_stream_progress_t*) -> isoline_error_t* { return nullptr; },
        nullptr,
        nullptr));
    auto const zeros = isoline_component_value_case_index(rig.values, root) == 0
                       && isoline_component_value_flag_bits(rig.values, root) == 0;
    return string == ISOLINE_ERROR_INVALID_ARGUMENT && handle == string && stream == string && zeros ? string
                                                                                                     : 0;
}

/// A component store whose caps refuse every thread it would make: refused before the store is made.
auto componentStoreLimits() -> isoline_error_code_t
{
    auto* const engine = wasm_engine_new();
    auto* options = static_cast<isoline_component_store_options_t*>(nullptr);
    isoline_error_delete(isoline_component_store_options_new(&options));
    isoline_error_delete(
        isoline_component_store_options_set_limit(options, ISOLINE_COMPONENT_LIMIT_THREADS, 0));
    auto* store = static_cast<isoline_component_store_t*>(nullptr);
    auto const code = codeOf(isoline_component_store_new(engine, options, &store));
    isoline_component_store_delete(store);
    isoline_component_store_options_delete(options);
    wasm_engine_delete(engine);
    return code;
}

/// The host's WIT and a component that re-exports its asynchronous `slow`.
constexpr auto AsyncHostWit =
    std::string_view { "package local:host;\ninterface api {\n  slow: async func();\n}\n" };
constexpr auto UsesAsyncHost = std::string_view { R"((component
  (import "local:host/api" (instance $api (export "slow" (func async))))
  (alias export $api "slow" (func $slow))
  (export "slow" (func $slow))
))" };

/// What the misuses of one host completion answered, inside its start.
struct CompletionMisuses
{
    std::array<isoline_error_code_t, 4> codes {}; ///< Each misuse's code.
};

void ISOLINE_CALL misuseCompletion(void* context,
                                   isoline_component_caller_t* /*caller*/,
                                   isoline_component_values_t const* /*arguments*/,
                                   isoline_host_completion_t* completion)
{
    auto& misuses = *static_cast<CompletionMisuses*>(context);
    auto const noCancel = [](void*, isoline_host_completion_t*) {
    };
    misuses.codes[0] = codeOf(isoline_host_completion_cancelled(completion));
    isoline_error_delete(isoline_host_completion_on_cancel(completion, noCancel, nullptr, nullptr));
    misuses.codes[1] = codeOf(isoline_host_completion_on_cancel(completion, noCancel, nullptr, nullptr));
    isoline_error_delete(isoline_host_completion_fail(completion, 1));
    misuses.codes[2] = codeOf(isoline_host_completion_fail(completion, 2));
    misuses.codes[3] = codeOf(isoline_host_completion_resolve(
        completion,
        [](void*, isoline_component_value_builder_t*) { return static_cast<isoline_error_t*>(nullptr); },
        nullptr,
        nullptr));
    isoline_host_completion_release(completion);
}

/// A host completion settled twice, cancelled unasked, and given a second cancel callback: INVALID_ARGUMENT,
/// each, never the C++ completion's precondition.
auto hostCompletionMisused() -> isoline_error_code_t
{
    auto misuses = CompletionMisuses {};
    auto* const engine = wasm_engine_new();
    auto const bytes = isoline::component::runtime::testing::componentOfText(UsesAsyncHost);
    auto* component = static_cast<isoline_component_t*>(nullptr);
    isoline_error_delete(isoline_component_new(
        engine, nullptr, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), &component));
    auto* host = static_cast<isoline_component_interface_t*>(nullptr);
    isoline_error_delete(isoline_component_interface_new(
        AsyncHostWit.data(), AsyncHostWit.size(), "local:host/api", 14, &host));
    isoline_error_delete(
        isoline_component_interface_bind_async_func(host, "slow", 4, misuseCompletion, &misuses, nullptr));
    auto* linker = static_cast<isoline_component_linker_t*>(nullptr);
    isoline_error_delete(isoline_component_linker_new(nullptr, &linker));
    isoline_error_delete(isoline_component_linker_define_interface(linker, host));
    auto* store = static_cast<isoline_component_store_t*>(nullptr);
    isoline_error_delete(isoline_component_store_new(engine, nullptr, &store));
    auto* instance = static_cast<isoline_component_instance_t*>(nullptr);
    isoline_error_delete(isoline_component_instantiate(store, component, linker, &instance));
    auto* slow = static_cast<isoline_component_func_t*>(nullptr);
    isoline_error_delete(isoline_component_instance_func(instance, "slow", 4, &slow));
    auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
    isoline_error_delete(isoline_component_func_arguments(slow, &builder));
    auto* arguments = static_cast<isoline_component_values_t*>(nullptr);
    isoline_error_delete(isoline_component_value_builder_finish(builder, &arguments));
    auto* call = static_cast<isoline_call_t*>(nullptr);
    auto* trap = static_cast<wasm_trap_t*>(nullptr);
    isoline_error_delete(isoline_component_func_call_async(slow, arguments, &call, &trap));
    wasm_trap_delete(trap);
    isoline_call_delete(call);
    isoline_component_values_delete(arguments);
    isoline_component_value_builder_delete(builder);
    isoline_component_func_delete(slow);
    isoline_component_instance_delete(instance);
    isoline_component_store_delete(store);
    isoline_component_linker_delete(linker);
    isoline_component_interface_delete(host);
    isoline_component_delete(component);
    wasm_engine_delete(engine);
    return std::ranges::all_of(misuses.codes,
                               [](auto code) { return code == ISOLINE_ERROR_INVALID_ARGUMENT; })
               ? ISOLINE_ERROR_INVALID_ARGUMENT
               : 0;
}

/// A component that exports WASI's wait-for as it imports it.
constexpr auto Waits = std::string_view { R"((component
  (import "wasi:clocks/monotonic-clock@0.3.2" (instance $clock
    (export "wait-for" (func async (param "how-long" u64)))))
  (alias export $clock "wait-for" (func $wait-for))
  (export "wait-for" (func $wait-for))
))" };

/// How a host call of endsOfArguments() ends.
enum class CallEnd : uint8_t
{
    Settled,      ///< It returns.
    Cancelled,    ///< Its caller cancels it.
    StoreDeleted, ///< Its store is deleted while it runs.
    HostDeleted,  ///< Its store's WASI host is, and then the store.
};

/// A WASI host call that ends in every order: its argument, unlike a C host function's, is charged to the
/// store until the host settles the call or lets go of it. Gives 0: an ordering kept, nothing refused.
auto endsOfArguments() -> isoline_error_code_t
{
    auto const bytes = isoline::component::runtime::testing::componentOfText(Waits);
    for (auto const end:
         { CallEnd::Settled, CallEnd::Cancelled, CallEnd::StoreDeleted, CallEnd::HostDeleted })
    {
        auto* const engine = wasm_engine_new();
        auto* component = static_cast<isoline_component_t*>(nullptr);
        REQUIRE(isoline_component_new(
                    engine, nullptr, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), &component)
                == nullptr);
        auto* host = static_cast<isoline_wasi_host_t*>(nullptr);
        REQUIRE(isoline_wasi_host_new(nullptr, &host) == nullptr);
        auto* linker = static_cast<isoline_component_linker_t*>(nullptr);
        REQUIRE(isoline_component_linker_new(nullptr, &linker) == nullptr);
        REQUIRE(isoline_wasi_host_define(host, linker) == nullptr);
        auto* store = static_cast<isoline_component_store_t*>(nullptr);
        REQUIRE(isoline_component_store_new_wasi(engine, nullptr, host, nullptr, &store) == nullptr);
        auto* instance = static_cast<isoline_component_instance_t*>(nullptr);
        REQUIRE(isoline_component_instantiate(store, component, linker, &instance) == nullptr);
        auto* wait = static_cast<isoline_component_func_t*>(nullptr);
        REQUIRE(isoline_component_instance_func(instance, "wait-for", 8, &wait) == nullptr);
        auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
        REQUIRE(isoline_component_func_arguments(wait, &builder) == nullptr);
        // Nanoseconds. The call to settle waits too: a wait that is over at once never runs as a call.
        constexpr auto Hour = uint64_t { 3'600'000'000'000 };
        constexpr auto Short = uint64_t { 50'000'000 };
        REQUIRE(isoline_component_value_builder_scalar(builder, end == CallEnd::Settled ? Short : Hour)
                == nullptr);
        auto* arguments = static_cast<isoline_component_values_t*>(nullptr);
        REQUIRE(isoline_component_value_builder_finish(builder, &arguments) == nullptr);
        auto* call = static_cast<isoline_call_t*>(nullptr);
        auto* trap = static_cast<wasm_trap_t*>(nullptr);
        REQUIRE(isoline_component_func_call_async(wait, arguments, &call, &trap) == nullptr);
        REQUIRE(trap == nullptr);
        CHECK(isoline_call_state(call) == ISOLINE_CALL_RUNNING);

        if (end == CallEnd::Cancelled)
            CHECK(isoline_call_cancel(call) == nullptr);
        if (end == CallEnd::Settled || end == CallEnd::Cancelled)
        {
            constexpr auto Timeout = uint64_t { 10'000'000'000 };
            auto outcome = isoline_run_outcome_t { ISOLINE_RUN_IDLE };
            CHECK(isoline_wasi_host_run_until(host, store, call, Timeout, &outcome) == nullptr);
            CHECK(outcome == ISOLINE_RUN_DONE);
        }
        if (end == CallEnd::HostDeleted)
            isoline_wasi_host_delete(host);
        isoline_component_store_delete(store);
        if (end != CallEnd::HostDeleted)
            isoline_wasi_host_delete(host);
        isoline_call_delete(call);
        isoline_component_values_delete(arguments);
        isoline_component_value_builder_delete(builder);
        isoline_component_func_delete(wait);
        isoline_component_instance_delete(instance);
        isoline_component_linker_delete(linker);
        isoline_component_delete(component);
        wasm_engine_delete(engine);
    }
    return 0;
}

using Scenario = isoline_error_code_t (*)();

/// Each row's scenario, by site: what the C API answers the input that would violate the site's
/// preconditions. The rows of a code every store-bound handle gives after its store's end, and the orderings,
/// share one each.
auto scenarios() -> std::map<std::string_view, Scenario>
{
    auto table = std::map<std::string_view, Scenario> {
        { "isoline::api::Engine::Engine", &unmetPrerequisite },
        { "isoline::api::chooseEngine", &unmetPrerequisite },
        { "isoline::api::Engine::load", &moduleTooLarge },
        { "isoline::validate::specMessage", &invalidModule },
        { "isoline::api::Store::define", &reentryDefine },
        { "isoline::api::Store::defineGlobal", &reentryDefineGlobal },
        { "isoline::api::Store::defineMemory", &reentryDefineMemory },
        { "isoline::api::Store::defineTable", &reentryDefineTable },
        { "isoline::api::Store::instantiateByPosition", &reentryInstantiate },
        { "isoline::runtime::HostContext::callerMemory", &reentryCallerMemory },
        { "isoline::runtime::nullReference", &valueOfAnotherKind },
        { "isoline::api::Engine::precompileWithProof", &cachedModuleTooLarge },
        { "isoline::cache::hashModule", &cachedModuleTooLarge },
        { "isoline::api::Engine::loadPrecompiled", &foreignObject },
        { "isoline::cache::openUserDirectory", &relativeCacheDirectory },
        { "isoline::cache::loadOrCreateKey", &cacheOrderings },
        { "isoline::cache::DirectoryCacheStorage::open", &cacheOrderings },
        { "isoline::cache::sealObject", &cacheOrderings },
        { "isoline::cache::MacKey::generate", &cacheOrderings },
        { "isoline::cache::Cache::keyFor", &cacheOrderings },
        { "isoline::cache::MacKey::fromBytes", &keyedEngine },
        { "isoline::cache::verifyObject", &foreignObject },
        { "core::fs::makeNativeDescriptorFileSystem", &cacheOrderings },
        { "isoline::cache::Cache::lookup", &cacheOrderings },
        { "isoline::cache::Cache::store", &cacheOrderings },
        { "isoline::component::api::Component::load", &componentTooLarge },
        { "isoline::component::validate::specMessage", &invalidComponent },
        { "isoline::component::canonical::ValueBuilder::scalar", &spentValueBuilder },
        { "isoline::component::canonical::ValueBuilder::string", &spentValueBuilder },
        { "isoline::component::canonical::ValueBuilder::begin", &spentValueBuilder },
        { "isoline::component::canonical::ValueBuilder::end", &spentValueBuilder },
        { "isoline::component::canonical::ValueBuilder::resource", &spentValueBuilder },
        { "isoline::component::canonical::ValueBuilder::finish", &spentValueBuilder },
        { "isoline::component::canonical::Values::root", &valueRootPastEnd },
        { "isoline::component::canonical::ValueView::string", &componentValueOfAnotherKind },
        { "isoline::component::canonical::ValueView::resource", &componentValueOfAnotherKind },
        { "isoline::component::canonical::ValueView::endValue", &componentValueOfAnotherKind },
        { "isoline::component::canonical::ValueBuilder::endValue", &spentValueBuilder },
        { "isoline::component::api::ComponentStore::ComponentStore", &componentStoreLimits },
        { "isoline::component::runtime::HostSettlement::settle", &hostCompletionMisused },
        { "isoline::component::runtime::HostSettlement::settleCancelled", &hostCompletionMisused },
        { "isoline::component::runtime::HostSettlement::onCancel", &hostCompletionMisused },
        { "isoline::component::canonical::LiveCharge::~LiveCharge", &endsOfArguments },
    };
    for (auto const& row: PreconditionRows)
    {
        if (table.contains(row.site))
            continue;
        if (row.code == ISOLINE_ERROR_STORE_DELETED)
            table.emplace(row.site, &afterStoreDelete);
        else if (row.code == 0)
            table.emplace(row.site, &teardowns);
    }
    return table;
}

} // namespace

TEST_CASE("Preconditions.everyRowRefusesWithoutAbort")
{
    // A precondition reached is named before the process aborts: the case cannot pass by surviving it.
    core::setFailHandler(
        [](std::string_view text, std::string_view message, std::string_view file, int line) {
            std::println(stderr,
                         "Preconditions: a precondition was reached from C: {} {} ({}:{})",
                         message,
                         text,
                         file,
                         line);
        });
    auto const table = scenarios();
    // Rows that share a scenario share its one run.
    auto answers = std::map<Scenario, isoline_error_code_t> {};
    for (auto const& row: PreconditionRows)
    {
        INFO("site " << row.site << ", guard " << row.guard);
        REQUIRE(table.contains(row.site));
        auto const scenario = table.at(row.site);
        if (!answers.contains(scenario))
            answers.emplace(scenario, scenario());
        CHECK(answers.at(scenario) == row.code);
    }
    core::setFailHandler({});
}
