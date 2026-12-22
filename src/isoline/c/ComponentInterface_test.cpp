// SPDX-License-Identifier: Apache-2.0
//
// WIT host interfaces through the C API (plan P17b, Task 4): host functions bound by name to C callbacks,
// with their arguments and results built from the host's own WIT text (records and variants included), a
// callback's error reaching the caller, unbound items refused by name, and host resources whose copies share
// one identity, destroyed once when the guest drops them, their contexts finalized once nothing can call
// them. The WIT errors a C program sees (positions, an external package, hostile text) are
// tests/c/interface_test.c.

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/c/detail/ComponentHandles.hpp>
#include <isoline/c/detail/ComponentInterface.hpp>
#include <isoline/c/isoline.h>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>

namespace
{

/// The host's WIT: the interface local:host/api.
constexpr auto HostWit = std::string_view { R"(package local:host;

interface api {
  record point { x: u32, y: u32 }
  variant shape { none, num(u32) }
  resource counter;
  add: func(a: u32, b: u32) -> u32;
  classify: func(p: point) -> shape;
  make: func(n: u32) -> counter;
  fail: func();
}
)" };

/// Imports local:host/api and re-exports its functions; "dropit" drops the counter it is given.
constexpr auto UsesHost = std::string_view { R"((component
  (import "local:host/api" (instance $api
    (export "counter" (type $c (sub resource)))
    (type $point' (record (field "x" u32) (field "y" u32)))
    (export "point" (type $point (eq $point')))
    (type $shape' (variant (case "none") (case "num" u32)))
    (export "shape" (type $shape (eq $shape')))
    (export "add" (func (param "a" u32) (param "b" u32) (result u32)))
    (export "classify" (func (param "p" $point) (result $shape)))
    (export "make" (func (param "n" u32) (result (own $c))))
    (export "fail" (func))
  ))
  (alias export $api "counter" (type $counter))
  (alias export $api "add" (func $add))
  (alias export $api "classify" (func $classify))
  (alias export $api "make" (func $make))
  (alias export $api "fail" (func $fail))
  (core func $drop (canon resource.drop $counter))
  (core module $M
    (import "" "drop" (func $drop (param i32)))
    (func (export "dropit") (param i32) (call $drop (local.get 0))))
  (core instance $m (instantiate $M (with "" (instance (export "drop" (func $drop))))))
  (func $dropit (param "c" (own $counter)) (canon lift (core func $m "dropit")))
  (export "add" (func $add))
  (export "classify" (func $classify))
  (export "make" (func $make))
  (export "fail" (func $fail))
  (export "dropit" (func $dropit))
))" };

/// The code of @p error, which it deletes; 0 for none.
auto codeOf(isoline_error_t* error) -> isoline_error_code_t
{
    auto const code = error == nullptr ? 0 : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/// The message of @p error, which it deletes.
auto messageOf(isoline_error_t* error) -> std::string
{
    auto message = std::string { isoline_error_message(error), isoline_error_message_length(error) };
    isoline_error_delete(error);
    return message;
}

/// The u32 at root @p index of @p values.
auto u32At(isoline_component_values_t const* values, std::size_t index) -> uint32_t
{
    auto value = isoline_component_value_t {};
    REQUIRE(isoline_component_values_root(values, index, &value) == nullptr);
    return static_cast<uint32_t>(isoline_component_value_scalar_bits(values, value));
}

/// What the callbacks saw and did.
struct Host
{
    isoline_component_resource_type_t* counter = nullptr;  ///< The type make() returns an own of.
    isoline_component_resource_type_t* makeWith = nullptr; ///< The handle make() names it by.
    std::vector<uint32_t> destroyed {};                    ///< What destroy() was called with.
    int finalized = 0;                                     ///< How often a finalizer ran.
    std::string failMessage = "the widget store is empty"; ///< What fail() fails with.
};

auto ISOLINE_CALL add(void* /*context*/,
                      isoline_component_caller_t* /*caller*/,
                      isoline_component_values_t const* arguments,
                      isoline_component_value_builder_t* results) -> isoline_error_t*
{
    return isoline_component_value_builder_scalar(results, u32At(arguments, 0) + u32At(arguments, 1));
}

auto ISOLINE_CALL classify(void* /*context*/,
                           isoline_component_caller_t* /*caller*/,
                           isoline_component_values_t const* arguments,
                           isoline_component_value_builder_t* results) -> isoline_error_t*
{
    auto point = isoline_component_value_t {};
    if (auto* error = isoline_component_values_root(arguments, 0, &point))
        return error;
    auto x = isoline_component_value_t {};
    auto y = isoline_component_value_t {};
    if (!isoline_component_value_first_child(arguments, point, &x)
        || !isoline_component_value_next_sibling(arguments, point, x, &y))
        return isoline_error_new(ISOLINE_ERROR_EMBEDDER, "no point", 8);
    auto const sum =
        isoline_component_value_scalar_bits(arguments, x) + isoline_component_value_scalar_bits(arguments, y);
    if (auto* error = isoline_component_value_builder_begin(results, sum == 0 ? 0 : 1))
        return error;
    if (sum != 0)
        if (auto* error = isoline_component_value_builder_scalar(results, sum))
            return error;
    return isoline_component_value_builder_end(results);
}

auto ISOLINE_CALL make(void* context,
                       isoline_component_caller_t* caller,
                       isoline_component_values_t const* arguments,
                       isoline_component_value_builder_t* results) -> isoline_error_t*
{
    auto& host = *static_cast<Host*>(context);
    auto resourceType = uint32_t { 0 };
    if (auto* error = isoline_component_new_own(caller, host.makeWith, u32At(arguments, 0), &resourceType))
        return error;
    return isoline_component_value_builder_resource(results, resourceType, u32At(arguments, 0));
}

auto ISOLINE_CALL fail(void* context,
                       isoline_component_caller_t* /*caller*/,
                       isoline_component_values_t const* /*arguments*/,
                       isoline_component_value_builder_t* /*results*/) -> isoline_error_t*
{
    auto const& message = static_cast<Host*>(context)->failMessage;
    return isoline_error_new(ISOLINE_ERROR_EMBEDDER, message.data(), message.size());
}

void ISOLINE_CALL destroy(void* context, uint32_t representation)
{
    static_cast<Host*>(context)->destroyed.push_back(representation);
}

void ISOLINE_CALL finalize(void* context)
{
    ++static_cast<Host*>(context)->finalized;
}

/// Which of the interface's items a rig leaves unbound.
enum class Unbound : uint8_t
{
    None,
    Fail,
    Counter,
};

/// An interface of HostWit bound to Host's callbacks, a linker it is defined in, and a store with an instance
/// of UsesHost.
struct Rig
{
    explicit Rig(Host& host, Unbound unbound = Unbound::None): host { host }, engine { wasm_engine_new() }
    {
        auto const bytes = isoline::component::runtime::testing::componentOfText(UsesHost);
        REQUIRE(isoline_component_new(
                    engine, nullptr, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), &component)
                == nullptr);
        REQUIRE(isoline_component_resource_type_new("counter", 7, destroy, &host, finalize, &host.counter)
                == nullptr);
        host.makeWith = host.makeWith == nullptr ? host.counter : host.makeWith;
        REQUIRE(isoline_component_interface_new(
                    HostWit.data(), HostWit.size(), "local:host/api", 14, &hostInterface)
                == nullptr);
        REQUIRE(isoline_component_interface_bind_func(hostInterface, "add", 3, add, &host, finalize)
                == nullptr);
        REQUIRE(isoline_component_interface_bind_func(hostInterface, "classify", 8, classify, &host, nullptr)
                == nullptr);
        REQUIRE(isoline_component_interface_bind_func(hostInterface, "make", 4, make, &host, nullptr)
                == nullptr);
        if (unbound != Unbound::Fail)
            REQUIRE(isoline_component_interface_bind_func(hostInterface, "fail", 4, fail, &host, nullptr)
                    == nullptr);
        if (unbound != Unbound::Counter)
            REQUIRE(isoline_component_interface_bind_resource(hostInterface, "counter", 7, host.counter)
                    == nullptr);
        REQUIRE(isoline_component_linker_new(nullptr, &linker) == nullptr);
        REQUIRE(isoline_component_store_new(engine, nullptr, &store) == nullptr);
    }
    Rig(Rig const&) = delete;
    Rig(Rig&&) = delete;
    Rig& operator=(Rig const&) = delete;
    Rig& operator=(Rig&&) = delete;
    ~Rig()
    {
        isoline_component_instance_delete(instance);
        isoline_component_store_delete(store);
        isoline_component_linker_delete(linker);
        isoline_component_interface_delete(hostInterface);
        if (host.makeWith != host.counter)
            isoline_component_resource_type_delete(host.makeWith);
        isoline_component_resource_type_delete(host.counter);
        isoline_component_delete(component);
        wasm_engine_delete(engine);
    }

    /// Defines the interface and instantiates UsesHost.
    void instantiate()
    {
        REQUIRE(isoline_component_linker_define_interface(linker, hostInterface) == nullptr);
        REQUIRE(isoline_component_instantiate(store, component, linker, &instance) == nullptr);
    }

    /// Calls the export @p name with u32 arguments @p args: its results, or null when it trapped (@p trap).
    auto call(std::string_view name, std::vector<uint64_t> const& args, wasm_trap_t** trap = nullptr) const
        -> isoline_component_values_t*
    {
        auto* func = static_cast<isoline_component_func_t*>(nullptr);
        REQUIRE(isoline_component_instance_func(instance, name.data(), name.size(), &func) == nullptr);
        auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
        REQUIRE(isoline_component_func_arguments(func, &builder) == nullptr);
        for (auto const arg: args)
            REQUIRE(isoline_component_value_builder_scalar(builder, arg) == nullptr);
        auto* arguments = static_cast<isoline_component_values_t*>(nullptr);
        REQUIRE(isoline_component_value_builder_finish(builder, &arguments) == nullptr);
        isoline_component_value_builder_delete(builder);
        auto* results = static_cast<isoline_component_values_t*>(nullptr);
        auto* localTrap = static_cast<wasm_trap_t*>(nullptr);
        REQUIRE(isoline_component_func_call(func, arguments, &results, trap != nullptr ? trap : &localTrap)
                == nullptr);
        if (localTrap != nullptr)
            wasm_trap_delete(localTrap);
        isoline_component_values_delete(arguments);
        isoline_component_func_delete(func);
        return results;
    }

    Host& host;
    wasm_engine_t* engine = nullptr;
    isoline_component_t* component = nullptr;
    isoline_component_interface_t* hostInterface = nullptr;
    isoline_component_linker_t* linker = nullptr;
    isoline_component_store_t* store = nullptr;
    isoline_component_instance_t* instance = nullptr;
};

} // namespace

TEST_CASE("interface.hostFuncCalledWithArguments", "[c-api][component]")
{
    auto host = Host {};
    auto rig = Rig { host };
    rig.instantiate();
    auto* results = rig.call("add", { 2, 40 });
    REQUIRE(results != nullptr);
    CHECK(u32At(results, 0) == 42);
    isoline_component_values_delete(results);
}

TEST_CASE("interface.recordAndVariantTypes", "[c-api][component]")
{
    auto host = Host {};
    auto rig = Rig { host };
    rig.instantiate();
    auto* func = static_cast<isoline_component_func_t*>(nullptr);
    REQUIRE(isoline_component_instance_func(rig.instance, "classify", 8, &func) == nullptr);
    auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
    REQUIRE(isoline_component_func_arguments(func, &builder) == nullptr);
    REQUIRE(isoline_component_value_builder_begin(builder, 2) == nullptr);
    REQUIRE(isoline_component_value_builder_scalar(builder, 3) == nullptr);
    REQUIRE(isoline_component_value_builder_scalar(builder, 4) == nullptr);
    REQUIRE(isoline_component_value_builder_end(builder) == nullptr);
    auto* arguments = static_cast<isoline_component_values_t*>(nullptr);
    REQUIRE(isoline_component_value_builder_finish(builder, &arguments) == nullptr);
    isoline_component_value_builder_delete(builder);
    auto* results = static_cast<isoline_component_values_t*>(nullptr);
    REQUIRE(isoline_component_func_call(func, arguments, &results, nullptr) == nullptr);
    auto shape = isoline_component_value_t {};
    REQUIRE(isoline_component_values_root(results, 0, &shape) == nullptr);
    CHECK(isoline_component_value_kind(results, shape) == ISOLINE_COMPONENT_KIND_VARIANT);
    CHECK(isoline_component_value_case_index(results, shape) == 1);
    auto payload = isoline_component_value_t {};
    REQUIRE(isoline_component_value_first_child(results, shape, &payload));
    CHECK(isoline_component_value_scalar_bits(results, payload) == 7);
    isoline_component_values_delete(results);
    isoline_component_values_delete(arguments);
    isoline_component_func_delete(func);
}

TEST_CASE("interface.hostErrorMessageReachesCaller", "[c-api][component]")
{
    auto host = Host {};
    auto rig = Rig { host };
    rig.instantiate();
    auto* trap = static_cast<wasm_trap_t*>(nullptr);
    CHECK(rig.call("fail", {}, &trap) == nullptr);
    REQUIRE(trap != nullptr);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_HOST_FAILURE);
    auto message = wasm_message_t {};
    wasm_trap_message(trap, &message);
    CHECK(std::string_view { message.data, message.size }.find(host.failMessage) != std::string_view::npos);
    wasm_byte_vec_delete(&message);
    wasm_trap_delete(trap);
    CHECK(isoline_component_store_lockdown_state(rig.store) == ISOLINE_STORE_LOCKED_DOWN);
}

TEST_CASE("interface.unboundFunctionRefused", "[c-api][component]")
{
    auto host = Host {};
    auto rig = Rig { host, Unbound::Fail };
    auto* const error = isoline_component_linker_define_interface(rig.linker, rig.hostInterface);
    REQUIRE(error != nullptr);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_WIT);
    CHECK(messageOf(error).find("fail") != std::string::npos);
}

TEST_CASE("interface.unboundResourceRefused", "[c-api][component]")
{
    auto host = Host {};
    auto rig = Rig { host, Unbound::Counter };
    auto* const error = isoline_component_linker_define_interface(rig.linker, rig.hostInterface);
    REQUIRE(error != nullptr);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_WIT);
    CHECK(messageOf(error).find("counter") != std::string::npos);
}

TEST_CASE("interface.unknownItemRefused", "[c-api][component]")
{
    auto host = Host {};
    auto rig = Rig { host };
    CHECK(codeOf(isoline_component_interface_bind_func(rig.hostInterface, "sub", 3, add, nullptr, nullptr))
          == ISOLINE_ERROR_WIT);
    CHECK(codeOf(isoline_component_interface_bind_func(rig.hostInterface, "add", 3, add, nullptr, nullptr))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_component_interface_bind_resource(rig.hostInterface, "point", 5, host.counter))
          == ISOLINE_ERROR_WIT);
}

TEST_CASE("interface.resourceIdentitySharedByCopies", "[c-api][component]")
{
    auto host = Host {};
    host.makeWith = nullptr;
    auto rig = Rig { host };
    // make() names the counter by a copy of the handle the interface was bound with: the same resource type.
    host.makeWith = isoline_component_resource_type_copy(host.counter);
    REQUIRE(host.makeWith != nullptr);
    CHECK(host.makeWith->type == host.counter->type);
    rig.instantiate();
    auto* results = rig.call("make", { 9 });
    REQUIRE(results != nullptr);
    auto own = isoline_component_value_t {};
    REQUIRE(isoline_component_values_root(results, 0, &own) == nullptr);
    CHECK(isoline_component_value_kind(results, own) == ISOLINE_COMPONENT_KIND_OWN);
    isoline_component_values_delete(results);

    // A type made apart is another, whatever its name: the store imported none of it.
    auto* other = static_cast<isoline_component_resource_type_t*>(nullptr);
    REQUIRE(isoline_component_resource_type_new("counter", 7, nullptr, nullptr, nullptr, &other) == nullptr);
    CHECK_FALSE(other->type == host.counter->type);
    isoline_component_resource_type_delete(host.makeWith);
    host.makeWith = other;
    auto* trap = static_cast<wasm_trap_t*>(nullptr);
    CHECK(rig.call("make", { 9 }, &trap) == nullptr);
    CHECK(trap != nullptr);
    wasm_trap_delete(trap);
}

TEST_CASE("interface.resourceDestroyedOnceAtDrop", "[c-api][component]")
{
    auto host = Host {};
    {
        auto rig = Rig { host };
        rig.instantiate();
        auto* made = rig.call("make", { 7 });
        REQUIRE(made != nullptr);
        auto own = isoline_component_value_t {};
        REQUIRE(isoline_component_values_root(made, 0, &own) == nullptr);
        auto resourceType = uint32_t { 0 };
        auto representation = uint64_t { 0 };
        REQUIRE(isoline_component_value_resource(made, own, &resourceType, &representation) == nullptr);
        CHECK(representation == 7);
        CHECK(host.destroyed.empty());

        auto* func = static_cast<isoline_component_func_t*>(nullptr);
        REQUIRE(isoline_component_instance_func(rig.instance, "dropit", 6, &func) == nullptr);
        auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
        REQUIRE(isoline_component_func_arguments(func, &builder) == nullptr);
        REQUIRE(isoline_component_value_builder_resource(builder, resourceType, representation) == nullptr);
        auto* arguments = static_cast<isoline_component_values_t*>(nullptr);
        REQUIRE(isoline_component_value_builder_finish(builder, &arguments) == nullptr);
        isoline_component_value_builder_delete(builder);
        auto* results = static_cast<isoline_component_values_t*>(nullptr);
        REQUIRE(isoline_component_func_call(func, arguments, &results, nullptr) == nullptr);
        CHECK(host.destroyed == std::vector<uint32_t> { 7 });
        isoline_component_values_delete(results);
        isoline_component_values_delete(arguments);
        isoline_component_values_delete(made);
        isoline_component_func_delete(func);
    }
    CHECK(host.destroyed == std::vector<uint32_t> { 7 });
}

TEST_CASE("interface.finalizerRunsWhenLinkerAndStoresGone", "[c-api][component]")
{
    auto host = Host {};
    auto rig = Rig { host };
    rig.instantiate();
    // add's context and the counter's are finalized once nothing can call them: the interface, the linker and
    // the store each hold them.
    isoline_component_interface_delete(rig.hostInterface);
    rig.hostInterface = nullptr;
    isoline_component_resource_type_delete(host.counter);
    host.counter = nullptr;
    host.makeWith = nullptr;
    isoline_component_linker_delete(rig.linker);
    rig.linker = nullptr;
    CHECK(host.finalized == 0);
    auto* results = rig.call("add", { 1, 1 });
    CHECK(u32At(results, 0) == 2);
    isoline_component_values_delete(results);
    isoline_component_instance_delete(rig.instance);
    rig.instance = nullptr;
    isoline_component_store_delete(rig.store);
    rig.store = nullptr;
    CHECK(host.finalized == 2);
}
