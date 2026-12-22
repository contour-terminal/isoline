// SPDX-License-Identifier: Apache-2.0
//
// Component stores through the C API (plan P17b, Task 3), the cases that need a host function: a store
// deleted from inside one of its own calls ends once the outermost call returns, never while it is busy, and
// an instantiation from inside a call is refused. Host functions from C come with Task 4; here a C++ one is
// defined on the C linker's own Linker. The rest is tests/c/component_call_test.c.

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/c/detail/ComponentHandles.hpp>
#include <isoline/c/detail/ComponentStoreContext.hpp>
#include <isoline/c/isoline.h>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>

namespace componentApi = isoline::component::api;

namespace
{

/// Exports "g", which calls the imported "f" and returns what it returns.
constexpr auto CallsHost = std::string_view { R"((component
  (import "f" (func $f (result u32)))
  (core func $lowered (canon lower (func $f)))
  (core module $M
    (import "" "f" (func $f (result i32)))
    (func (export "g") (result i32) (call $f)))
  (core instance $m (instantiate $M (with "" (instance (export "f" (func $lowered))))))
  (func (export "g") (result u32) (canon lift (core func $m "g")))
))" };

/// What the host function does inside the call, and what it saw.
struct Inside
{
    isoline_component_store_t* store = nullptr;     ///< Deleted from inside, when set.
    isoline_component_t const* component = nullptr; ///< Instantiated from inside, when set.
    isoline_component_linker_t const* linker = nullptr;
    isoline_error_code_t instantiated = 0; ///< The code the instantiation from inside gave.
};

/// The code of @p error, which it deletes; 0 for none.
auto codeOf(isoline_error_t* error) -> isoline_error_code_t
{
    auto const code = error == nullptr ? 0 : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/// A store with an instance of CallsHost, whose "f" runs @p inside.
struct Rig
{
    explicit Rig(Inside& inside): engine { wasm_engine_new() }
    {
        auto const bytes = isoline::component::runtime::testing::componentOfText(CallsHost);
        REQUIRE(isoline_component_new(
                    engine, nullptr, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), &component)
                == nullptr);
        REQUIRE(isoline_component_linker_new(nullptr, &linker) == nullptr);
        auto& cxx = linker->linker;
        auto const u32 = cxx.types().primitive(isoline::component::types::ValueKind::U32);
        auto const defined =
            cxx.defineFunction("f",
                               componentApi::testing::functionSpec({}, u32),
                               componentApi::testing::hostFunction(
                                   [&inside](componentApi::HostComponentContext&,
                                             isoline::component::canonical::Values const&,
                                             isoline::component::canonical::ValueBuilder& results)
                                       -> std::expected<void, isoline::api::HostFailure> {
                                       if (inside.component != nullptr)
                                       {
                                           auto* instance =
                                               static_cast<isoline_component_instance_t*>(nullptr);
                                           inside.instantiated = codeOf(isoline_component_instantiate(
                                               inside.store, inside.component, inside.linker, &instance));
                                           isoline_component_instance_delete(instance);
                                       }
                                       else if (inside.store != nullptr)
                                           isoline_component_store_delete(inside.store);
                                       results.scalar(42);
                                       return {};
                                   }));
        REQUIRE(defined.has_value());
        REQUIRE(isoline_component_store_new(engine, nullptr, &store) == nullptr);
        REQUIRE(isoline_component_instantiate(store, component, linker, &instance) == nullptr);
        REQUIRE(isoline_component_instance_func(instance, "g", 1, &func) == nullptr);
    }
    Rig(Rig const&) = delete;
    Rig(Rig&&) = delete;
    Rig& operator=(Rig const&) = delete;
    Rig& operator=(Rig&&) = delete;
    ~Rig()
    {
        isoline_component_func_delete(func);
        isoline_component_instance_delete(instance);
        isoline_component_store_delete(store);
        isoline_component_linker_delete(linker);
        isoline_component_delete(component);
        wasm_engine_delete(engine);
    }

    /// Calls "g": its result, or 0 when it failed.
    [[nodiscard]] auto call() const -> uint64_t
    {
        auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
        auto* arguments = static_cast<isoline_component_values_t*>(nullptr);
        auto* results = static_cast<isoline_component_values_t*>(nullptr);
        REQUIRE(isoline_component_func_arguments(func, &builder) == nullptr);
        REQUIRE(isoline_component_value_builder_finish(builder, &arguments) == nullptr);
        isoline_component_value_builder_delete(builder);
        auto* trap = static_cast<wasm_trap_t*>(nullptr);
        auto const error = codeOf(isoline_component_func_call(func, arguments, &results, &trap));
        isoline_component_values_delete(arguments);
        auto value = uint64_t { 0 };
        if (error == 0 && trap == nullptr && results != nullptr)
        {
            auto root = isoline_component_value_t {};
            REQUIRE(isoline_component_values_root(results, 0, &root) == nullptr);
            value = isoline_component_value_scalar_bits(results, root);
        }
        wasm_trap_delete(trap);
        isoline_component_values_delete(results);
        return value;
    }

    wasm_engine_t* engine = nullptr;
    isoline_component_t* component = nullptr;
    isoline_component_linker_t* linker = nullptr;
    isoline_component_store_t* store = nullptr;
    isoline_component_instance_t* instance = nullptr;
    isoline_component_func_t* func = nullptr;
};

} // namespace

TEST_CASE("ComponentStore.deleteInsideCallbackIsDeferred", "[c-api][component]")
{
    auto inside = Inside {};
    auto rig = Rig { inside };
    auto const alive = std::weak_ptr<isoline::c::detail::ComponentStoreContext> { rig.store->context };
    inside.store = rig.store;
    rig.store = nullptr; // deleted by the host function
    // The call returns normally: the store ended after it, not while it was busy.
    CHECK(rig.call() == 42);
    CHECK(alive.expired());
    // Every handle of it is refused now.
    auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
    CHECK(codeOf(isoline_component_func_arguments(rig.func, &builder)) == ISOLINE_ERROR_STORE_DELETED);
}

TEST_CASE("ComponentStore.instantiateInsideCallbackRefused", "[c-api][component]")
{
    auto inside = Inside {};
    auto rig = Rig { inside };
    inside.store = rig.store;
    inside.component = rig.component;
    inside.linker = rig.linker;
    CHECK(rig.call() == 42);
    CHECK(inside.instantiated == ISOLINE_ERROR_REENTRANT_CALL);
    CHECK(isoline_component_store_lockdown_state(rig.store) == ISOLINE_STORE_LIVE);
}

TEST_CASE("ComponentStore.deepNestingReadsIteratively", "[c-api][component]")
{
    // option<option<…<u8>>>, Depth deep, every case `some`: lifted, then read by a first_child loop alone, so
    // neither the lift nor the reader recurses whatever the depth.
    constexpr auto Depth = 100'000U;
    auto text = std::string { "(component\n  (type $t0 u8)\n" };
    for (auto const level: std::views::iota(1U, Depth + 1))
        text += std::format("  (type $t{} (option $t{}))\n", level, level - 1);
    text += std::format(R"(  (core module $M
    (memory (export "mem") 2)
    (func (export "f") (result i32) (memory.fill (i32.const 0) (i32.const 1) (i32.const {})) (i32.const 0)))
  (core instance $m (instantiate $M))
  (func (export "f") (result $t{}) (canon lift (core func $m "f") (memory (core memory $m "mem"))))
))",
                        Depth + 1,
                        Depth);
    auto const bytes = isoline::component::runtime::testing::componentOfText(text);
    auto* const engine = wasm_engine_new();
    auto* options = static_cast<isoline_component_options_t*>(nullptr);
    REQUIRE(isoline_component_options_new(&options) == nullptr);
    REQUIRE(isoline_component_options_set_limit(
                options, ISOLINE_COMPONENT_LIMIT_TYPE_DEPTH, uint64_t { 2 } * Depth)
            == nullptr);
    auto* component = static_cast<isoline_component_t*>(nullptr);
    auto* const loaded = isoline_component_new(
        engine, options, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), &component);
    if (loaded != nullptr)
        FAIL(isoline_error_message(loaded));
    auto* linker = static_cast<isoline_component_linker_t*>(nullptr);
    REQUIRE(isoline_component_linker_new(options, &linker) == nullptr);
    auto* storeOptions = static_cast<isoline_component_store_options_t*>(nullptr);
    REQUIRE(isoline_component_store_options_new(&storeOptions) == nullptr);
    REQUIRE(isoline_component_store_options_set_limit(
                storeOptions, ISOLINE_COMPONENT_LIMIT_TYPE_DEPTH, uint64_t { 2 } * Depth)
            == nullptr);
    auto* store = static_cast<isoline_component_store_t*>(nullptr);
    REQUIRE(isoline_component_store_new(engine, storeOptions, &store) == nullptr);
    auto* instance = static_cast<isoline_component_instance_t*>(nullptr);
    REQUIRE(isoline_component_instantiate(store, component, linker, &instance) == nullptr);
    auto* func = static_cast<isoline_component_func_t*>(nullptr);
    REQUIRE(isoline_component_instance_func(instance, "f", 1, &func) == nullptr);
    auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
    auto* arguments = static_cast<isoline_component_values_t*>(nullptr);
    REQUIRE(isoline_component_func_arguments(func, &builder) == nullptr);
    REQUIRE(isoline_component_value_builder_finish(builder, &arguments) == nullptr);
    auto* results = static_cast<isoline_component_values_t*>(nullptr);
    auto* trap = static_cast<wasm_trap_t*>(nullptr);
    REQUIRE(isoline_component_func_call(func, arguments, &results, &trap) == nullptr);
    REQUIRE(trap == nullptr);
    auto value = isoline_component_value_t {};
    REQUIRE(isoline_component_values_root(results, 0, &value) == nullptr);
    auto depth = 0U;
    while (isoline_component_value_kind(results, value) == ISOLINE_COMPONENT_KIND_OPTION)
    {
        CHECK(isoline_component_value_case_index(results, value) == 1);
        REQUIRE(isoline_component_value_first_child(results, value, &value));
        ++depth;
    }
    CHECK(depth == Depth);
    CHECK(isoline_component_value_scalar_bits(results, value) == 1);
    isoline_component_values_delete(results);
    isoline_component_values_delete(arguments);
    isoline_component_value_builder_delete(builder);
    isoline_component_func_delete(func);
    isoline_component_instance_delete(instance);
    isoline_component_store_delete(store);
    isoline_component_store_options_delete(storeOptions);
    isoline_component_linker_delete(linker);
    isoline_component_options_delete(options);
    isoline_component_delete(component);
    wasm_engine_delete(engine);
}
