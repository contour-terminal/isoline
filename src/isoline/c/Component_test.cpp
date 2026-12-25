// SPDX-License-Identifier: Apache-2.0
//
// Components through the C API (plan P17b, Task 1), the cases that need the C layer's own seams: a core
// module the loader refuses is named by its ordinal, and a component's core modules are served by the AOT
// cache from the second load on. The rest is tests/c/component_test.c, through the shared library.

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/c/detail/ComponentHandles.hpp>
#include <isoline/c/detail/Engine.hpp>
#include <isoline/c/isoline.h>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>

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

/// Loads every core module through the engine, but refuses ordinal @p refused.
class RefusingLoader final: public componentApi::ICoreModuleLoader
{
  public:
    RefusingLoader(isoline::api::Engine const& engine, uint32_t refused) noexcept:
        _inner { engine }, _refused { refused }
    {
    }

    [[nodiscard]] auto load(componentApi::CoreModuleKey key, std::span<std::byte const> bytes) noexcept
        -> std::expected<isoline::api::Module, isoline::api::LoadError> override
    {
        if (key.ordinal == _refused)
            return std::unexpected { isoline::api::LoadError {
                isoline::api::ModuleTooLarge { .bytes = bytes.size(), .limit = 0 } } };
        return _inner.load(key, bytes);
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
    auto const directory = scratch.cacheDirectory();
    auto* cacheOptions = static_cast<isoline_cache_options_t*>(nullptr);
    REQUIRE(isoline_cache_options_new(directory.data(), directory.size(), &cacheOptions) == nullptr);
    auto* cache = static_cast<isoline_cache_t*>(nullptr);
    REQUIRE(isoline_cache_open(cacheOptions, &cache) == nullptr);
    isoline_cache_options_delete(cacheOptions);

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

TEST_CASE("Component.keyRowsAreTheTables", "[c-api][component]")
{
    // Every gated feature and every cap has a key, numbered from 1 in enumerator order, named by its table.
    CHECK(std::string_view { isoline_component_feature_name(ISOLINE_COMPONENT_FEATURE_ASYNC) } == "cm-async");
    CHECK(isoline_component_feature_name(0) == nullptr);
    CHECK(std::string_view { isoline_component_feature_name(ISOLINE_COMPONENT_FEATURE_UNION) }.empty());
    CHECK(isoline_component_feature_name(ISOLINE_COMPONENT_FEATURE_UNION + 1) == nullptr);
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
