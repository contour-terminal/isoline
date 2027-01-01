// SPDX-License-Identifier: Apache-2.0
//
// Components through the C API (plan P17b, Task 1), the cases that need the C layer's own seams: a core
// module the loader refuses is named by its ordinal, and a component's core modules are served by the AOT
// cache from the second load on. The rest is tests/c/component_test.c, through the shared library.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/c/detail/Cache.hpp>
#include <isoline/c/detail/ComponentHandles.hpp>
#include <isoline/c/detail/Engine.hpp>
#include <isoline/c/isoline.h>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/testing/ContextSlotSample.hpp>

namespace detail = isoline::c::detail;
namespace componentApi = isoline::component::api;

namespace
{

/// A component of two core modules, each exporting one function the component lifts.
constexpr auto TwoModules = std::string_view { R"((component
  (core module $A (func (export "a") (result i32) (i32.const 1)))
  (core module $B (func (export "b") (result i32) (i32.const 2)))
  (core instance $a (instantiate $A))
  (core instance $b (instantiate $B))
  (func (export "a") (result u32) (canon lift (core func $a "a")))
  (func (export "b") (result u32) (canon lift (core func $b "b")))
))" };

/// The code of @p error, which it deletes; 0 for none.
auto codeOf(isoline_error_t* error) -> isoline_error_code_t
{
    auto const code = error == nullptr ? 0 : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/// The message of @p error.
auto messageOf(isoline_error_t const* error) -> std::string
{
    return { isoline_error_message(error) };
}

/// An engine of @p kind.
auto engineOf(isoline_execution_engine_t kind) -> wasm_engine_t*
{
    auto* options = static_cast<isoline_engine_options_t*>(nullptr);
    REQUIRE(isoline_engine_options_new(&options) == nullptr);
    REQUIRE(isoline_engine_options_set_engine(options, kind) == nullptr);
    auto* engine = static_cast<wasm_engine_t*>(nullptr);
    REQUIRE(isoline_engine_new(options, &engine) == nullptr);
    isoline_engine_options_delete(options);
    return engine;
}

/// Component options that load core modules through @p cache.
auto cachedOptions(isoline_cache_t* cache) -> isoline_component_options_t*
{
    auto* options = static_cast<isoline_component_options_t*>(nullptr);
    REQUIRE(isoline_component_options_new(&options) == nullptr);
    REQUIRE(isoline_component_options_set_cache(options, cache) == nullptr);
    return options;
}

/// @p text loaded as a component of @p engine under @p options.
auto componentOf(wasm_engine_t* engine, isoline_component_options_t const* options, std::string_view text)
    -> isoline_component_t*
{
    auto const bytes = isoline::component::runtime::testing::componentOfText(text);
    auto* component = static_cast<isoline_component_t*>(nullptr);
    auto* const error = isoline_component_new(
        engine, options, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), &component);
    if (error != nullptr)
        FAIL(messageOf(error));
    return component;
}

/// The statistics of @p cache.
auto statisticsOf(isoline_cache_t* cache) -> isoline_cache_statistics_t
{
    auto statistics = isoline_cache_statistics_t {};
    statistics.struct_size = sizeof(isoline_cache_statistics_t);
    isoline_cache_statistics(cache, &statistics);
    return statistics;
}

/// What the export "run" of @p component gives, a u32, in a store of its own.
auto runOf(wasm_engine_t* engine, isoline_component_t const* component) -> uint64_t
{
    auto* linker = static_cast<isoline_component_linker_t*>(nullptr);
    REQUIRE(isoline_component_linker_new(nullptr, &linker) == nullptr);
    auto* store = static_cast<isoline_component_store_t*>(nullptr);
    REQUIRE(isoline_component_store_new(engine, nullptr, &store) == nullptr);
    auto* instance = static_cast<isoline_component_instance_t*>(nullptr);
    REQUIRE(isoline_component_instantiate(store, component, linker, &instance) == nullptr);
    auto* function = static_cast<isoline_component_func_t*>(nullptr);
    REQUIRE(isoline_component_instance_func(instance, "run", 3, &function) == nullptr);
    auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
    REQUIRE(isoline_component_func_arguments(function, &builder) == nullptr);
    auto* arguments = static_cast<isoline_component_values_t*>(nullptr);
    REQUIRE(isoline_component_value_builder_finish(builder, &arguments) == nullptr);
    isoline_component_value_builder_delete(builder);
    auto* results = static_cast<isoline_component_values_t*>(nullptr);
    auto* trap = static_cast<wasm_trap_t*>(nullptr);
    REQUIRE(isoline_component_func_call(function, arguments, &results, &trap) == nullptr);
    REQUIRE(trap == nullptr);
    auto root = isoline_component_value_t {};
    REQUIRE(isoline_component_values_root(results, 0, &root) == nullptr);
    auto const value = isoline_component_value_scalar_bits(results, root);
    isoline_component_values_delete(results);
    isoline_component_values_delete(arguments);
    isoline_component_func_delete(function);
    isoline_component_instance_delete(instance);
    isoline_component_store_delete(store);
    isoline_component_linker_delete(linker);
    return value;
}

/// What run() of the ContextSlotModule @p module gives, instantiated alone with host functions: a get that
/// gives 5, and a set that forgets.
auto runAlone(isoline::api::Engine const& engine, isoline::api::Module const& module) -> uint32_t
{
    using isoline::api::HostContext;
    using isoline::api::Value;
    auto imports = isoline::api::Imports {};
    imports.define("env",
                   "__wasm_get_stack_pointer",
                   { .params = {}, .results = { isoline::binary::I32 } },
                   isoline::api::makeHostFunction(
                       [](HostContext&, std::span<Value const>, std::span<Value> results) noexcept
                           -> std::expected<void, isoline::api::HostFailure> {
                           results[0] = isoline::api::I32 { 5 };
                           return {};
                       }));
    imports.define(
        "env",
        "__wasm_set_stack_pointer",
        { .params = { isoline::binary::I32 }, .results = {} },
        isoline::api::makeHostFunction([](HostContext&, std::span<Value const>, std::span<Value>) noexcept
                                           -> std::expected<void, isoline::api::HostFailure> { return {}; }));
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto store = isoline::api::Store { engine, allocator };
    auto instance = store.instantiate(module, imports);
    REQUIRE(instance.has_value());
    auto const run = instance->function("run");
    REQUIRE(run.has_value());
    auto results = std::array<Value, 1> {};
    REQUIRE(instance->call(*run, {}, results).has_value());
    return std::get<isoline::api::I32>(results[0]).bits;
}

/// Loads every core module through the engine, but refuses ordinal @p refused.
class RefusingLoader final: public componentApi::ICoreModuleLoader
{
  public:
    RefusingLoader(isoline::api::Engine const& engine, uint32_t refused) noexcept:
        _inner { engine }, _refused { refused }
    {
    }

    [[nodiscard]] auto load(componentApi::CoreModuleKey key,
                            std::span<std::byte const> bytes,
                            std::span<isoline::runtime::ContextSlotImport const> contextSlots) noexcept
        -> std::expected<isoline::api::Module, isoline::api::LoadError> override
    {
        if (key.ordinal == _refused)
            return std::unexpected { isoline::api::LoadError {
                isoline::api::ModuleTooLarge { .bytes = bytes.size(), .limit = 0 } } };
        return _inner.load(key, bytes, contextSlots);
    }

  private:
    componentApi::EngineCoreModuleLoader _inner;
    uint32_t _refused;
};

/// A directory of the case's own beneath the system's temporary directory, removed with everything in it.
class ScratchDirectory
{
  public:
    ScratchDirectory():
        _path { std::filesystem::temp_directory_path()
                / ("isoline-component-cache-" + std::to_string(std::random_device {}())) }
    {
        std::filesystem::create_directories(_path);
    }
    ScratchDirectory(ScratchDirectory const&) = delete;
    ScratchDirectory(ScratchDirectory&&) = delete;
    ScratchDirectory& operator=(ScratchDirectory const&) = delete;
    ScratchDirectory& operator=(ScratchDirectory&&) = delete;
    ~ScratchDirectory()
    {
        auto error = std::error_code {};
        std::filesystem::remove_all(_path, error);
    }

    /// The cache directory beneath it.
    [[nodiscard]] auto cacheDirectory() const -> std::string { return (_path / "cache").string(); }

  private:
    std::filesystem::path _path;
};

/// An open cache beneath @p scratch.
auto openCache(ScratchDirectory const& scratch) -> isoline_cache_t*
{
    auto const directory = scratch.cacheDirectory();
    auto* options = static_cast<isoline_cache_options_t*>(nullptr);
    REQUIRE(isoline_cache_options_new(directory.data(), directory.size(), &options) == nullptr);
    auto* cache = static_cast<isoline_cache_t*>(nullptr);
    REQUIRE(isoline_cache_open(options, &cache) == nullptr);
    isoline_cache_options_delete(options);
    return cache;
}

/// The definitions of a `$env` whose stack pointer is a global of a core module, 100 at first.
constexpr auto OrdinaryWiring = std::string_view { R"(
  (core module $lib
    (global (mut i32) (i32.const 100))
    (func (export "__wasm_get_stack_pointer") (result i32) (global.get 0))
    (func (export "__wasm_set_stack_pointer") (param i32) (global.set 0 (local.get 0))))
  (core instance $env (instantiate $lib)))" };

} // namespace

TEST_CASE("Component.coreModuleErrorCarriesOrdinal", "[c-api][component]")
{
    auto* const engine = engineOf(ISOLINE_EXECUTION_ENGINE_INTERPRETER);
    auto const bytes = isoline::component::runtime::testing::componentOfText(TwoModules);
    auto loader = RefusingLoader { detail::engineOf(*engine), 1 };
    auto const loaded = detail::loadComponent(detail::engineOf(*engine),
                                              componentApi::ComponentConfig {},
                                              std::span<std::byte const> { bytes },
                                              loader);
    REQUIRE_FALSE(loaded.has_value());
    auto* const error = loaded.error();
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_CORE_MODULE_LOAD);
    CHECK(messageOf(error).starts_with("core module 1"));
    // The cause is what refused it, with the code of a module load's refusal.
    auto const* const cause = isoline_error_cause(error);
    REQUIRE(cause != nullptr);
    CHECK(isoline_error_code(cause) == ISOLINE_ERROR_MODULE_TOO_LARGE);
    isoline_error_delete(error);
    wasm_engine_delete(engine);
}

TEST_CASE("Component.throughCacheHitsSecondTime", "[c-api][component][cache]")
{
    if (codeOf(isoline_engine_availability(ISOLINE_EXECUTION_ENGINE_COMPILED)) != 0)
        SKIP("the compiled engine does not run here");
    auto const scratch = ScratchDirectory {};
    auto* const cache = openCache(scratch);

    auto* const engine = engineOf(ISOLINE_EXECUTION_ENGINE_COMPILED);
    auto* options = static_cast<isoline_component_options_t*>(nullptr);
    REQUIRE(isoline_component_options_new(&options) == nullptr);
    REQUIRE(isoline_component_options_set_cache(options, cache) == nullptr);
    auto const bytes = isoline::component::runtime::testing::componentOfText(TwoModules);
    for (auto const round: { 0U, 1U })
    {
        auto* component = static_cast<isoline_component_t*>(nullptr);
        REQUIRE(isoline_component_new(
                    engine, options, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), &component)
                == nullptr);
        CHECK(isoline_component_export_count(component) == 2);
        isoline_component_delete(component);
        auto statistics = isoline_cache_statistics_t {};
        statistics.struct_size = sizeof(isoline_cache_statistics_t);
        isoline_cache_statistics(cache, &statistics);
        // Two core modules: missed and stored by the first load, both hits of the second.
        CHECK(statistics.misses == 2);
        CHECK(statistics.hits == uint64_t { 2 } * round);
    }
    isoline_component_options_delete(options);
    wasm_engine_delete(engine);
    isoline_cache_delete(cache);
}

TEST_CASE("Component.sameModuleWiredTwoWaysThroughTheCache", "[c-api][component][cache]")
{
    if (codeOf(isoline_engine_availability(ISOLINE_EXECUTION_ENGINE_COMPILED)) != 0)
        SKIP("the compiled engine does not run here");
    // One module's bytes: alone, bound to the context built-ins and bound to ordinary functions. Its code for
    // the built-ins is an entry of its own; bound to ordinary functions it is the code it is alone, one entry
    // for both. The third entry is the core module that defines those functions.
    namespace fixtures = isoline::component::runtime::testing;
    auto const scratch = ScratchDirectory {};
    auto* const cache = openCache(scratch);
    auto* const engine = engineOf(ISOLINE_EXECUTION_ENGINE_COMPILED);
    auto* const options = cachedOptions(cache);
    // Named as in the components, as the name is among the bytes.
    auto const module = fixtures::coreModule(
        std::format("(module $main{})", isoline::runtime::testing::ContextSlotModuleFields));
    for (auto const round: { 0U, 1U })
    {
        CAPTURE(round);
        auto const alone = detail::loadCached(engine->state, *cache, module, {});
        REQUIRE(alone.has_value());
        CHECK((*alone)->module.contextSlots().empty());
        CHECK(runAlone(engine->state->engine, (*alone)->module) == 6);

        auto* const context = componentOf(engine, options, fixtures::stackPointerComponent());
        auto const& listed = context->component.coreModules()[0];
        CHECK(std::ranges::equal(listed.contextSlots(), isoline::runtime::testing::ContextSlotModuleList));
        CHECK(std::ranges::equal(listed.code()->contextSlots(),
                                 isoline::runtime::testing::ContextSlotModuleList));
        CHECK(runOf(engine, context) == 42);
        isoline_component_delete(context);

        auto* const ordinary = componentOf(engine, options, fixtures::stackPointerComponent(OrdinaryWiring));
        for (auto const& core: ordinary->component.coreModules())
            CHECK(core.code()->contextSlots().empty());
        CHECK(runOf(engine, ordinary) == 142);
        isoline_component_delete(ordinary);

        auto const statistics = statisticsOf(cache);
        CHECK(statistics.misses == 3);
        CHECK(statistics.hits == 1U + (4U * round));
    }
    isoline_component_options_delete(options);
    wasm_engine_delete(engine);
    isoline_cache_delete(cache);
}

TEST_CASE("Component.contextSlotsWithoutTheCache", "[c-api][component][cache]")
{
    // The ways past the cache keep the list: an engine that caches nothing, and a cache that serves none.
    namespace fixtures = isoline::component::runtime::testing;
    auto const scratch = ScratchDirectory {};
    auto* const cache = openCache(scratch);
    auto* const options = cachedOptions(cache);
    auto const check = [&](isoline_execution_engine_t kind) {
        auto* const engine = engineOf(kind);
        auto* const component = componentOf(engine, options, fixtures::stackPointerComponent());
        CHECK(std::ranges::equal(component->component.coreModules()[0].contextSlots(),
                                 isoline::runtime::testing::ContextSlotModuleList));
        CHECK(runOf(engine, component) == 42);
        isoline_component_delete(component);
        wasm_engine_delete(engine);
        CHECK(statisticsOf(cache).misses == 0);
    };
    check(ISOLINE_EXECUTION_ENGINE_INTERPRETER);
    if (codeOf(isoline_engine_availability(ISOLINE_EXECUTION_ENGINE_COMPILED)) == 0)
    {
        cache->health = detail::CacheHealth::Poisoned;
        check(ISOLINE_EXECUTION_ENGINE_COMPILED);
        cache->health = detail::CacheHealth::Usable;
    }
    isoline_component_options_delete(options);
    isoline_cache_delete(cache);
}

TEST_CASE("Component.keyRowsAreTheTables", "[c-api][component]")
{
    // Every gated feature and every cap has a key, numbered from 1 in enumerator order, named by its table.
    CHECK(std::string_view { isoline_component_feature_name(ISOLINE_COMPONENT_FEATURE_ASYNC) } == "cm-async");
    CHECK(isoline_component_feature_name(0) == nullptr);
    CHECK(isoline_component_feature_name(ISOLINE_COMPONENT_FEATURE_FORWARD + 1) == nullptr);
    CHECK(std::string_view { isoline_component_limit_name(ISOLINE_COMPONENT_LIMIT_COMPONENT_BYTES) }
          == "maxComponentBytes");
    CHECK(isoline_component_limit_name(ISOLINE_COMPONENT_LIMIT_FIBER_STACK_BYTES + 1) == nullptr);
    // A value past a 32-bit cap's width is refused; a 64-bit cap takes it.
    auto* options = static_cast<isoline_component_options_t*>(nullptr);
    REQUIRE(isoline_component_options_new(&options) == nullptr);
    CHECK(codeOf(isoline_component_options_set_limit(
              options, ISOLINE_COMPONENT_LIMIT_NESTING, UINT64_C(1) << 32U))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_component_options_set_limit(
              options, ISOLINE_COMPONENT_LIMIT_LIVE_VALUE_BYTES, UINT64_C(1) << 40U))
          == 0);
    CHECK(options->config.limits.maxLiveValueBytes == UINT64_C(1) << 40U);
    CHECK(codeOf(isoline_component_options_set_feature(
              options, ISOLINE_COMPONENT_FEATURE_FIXED_LENGTH_LISTS, ISOLINE_FEATURE_ENABLED))
          == 0);
    CHECK(options->config.features.contains(isoline::component::ComponentFeature::FixedLengthLists));
    CHECK(codeOf(isoline_component_options_set_feature(options, ISOLINE_COMPONENT_FEATURE_ASYNC, 2))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    isoline_component_options_delete(options);
}
