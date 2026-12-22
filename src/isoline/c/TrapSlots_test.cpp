// SPDX-License-Identifier: Apache-2.0
//
// The traps host functions park in their store (D4): a nested call's trap stays nested, claimed by the nested
// caller and gone from the slots, and a token claims its trap once, never another trap parked later.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>

#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/detail/Trap.hpp>
#include <isoline/c/isoline.h>

namespace
{

/* (module (import "h" "outer" (func $o)) (import "h" "inner" (func $i)) (func (export "run") call $o) (func
 * (export "inner") call $i)) */
constexpr auto NestedModule = std::to_array<uint8_t>({
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x04, 0x01, 0x60, 0x00, 0x00, 0x02,
    0x15, 0x02, 0x01, 0x68, 0x05, 0x6f, 0x75, 0x74, 0x65, 0x72, 0x00, 0x00, 0x01, 0x68, 0x05,
    0x69, 0x6e, 0x6e, 0x65, 0x72, 0x00, 0x00, 0x03, 0x03, 0x02, 0x00, 0x00, 0x07, 0x0f, 0x02,
    0x03, 0x72, 0x75, 0x6e, 0x00, 0x02, 0x05, 0x69, 0x6e, 0x6e, 0x65, 0x72, 0x00, 0x03, 0x0a,
    0x0b, 0x02, 0x04, 0x00, 0x10, 0x00, 0x0b, 0x04, 0x00, 0x10, 0x01, 0x0b,
});

/// What the callbacks below reach.
wasm_store_t* currentStore = nullptr;
wasm_func_t const* innerExport = nullptr;
wasm_trap_t* innerTrap = nullptr;
wasm_trap_t* nestedResult = nullptr;
std::size_t parkedInsideOuter = 0;

/// The inner host function: returns a trap of its own.
auto inner(wasm_val_vec_t const* /*args*/, wasm_val_vec_t* /*results*/) -> wasm_trap_t*
{
    auto message = wasm_message_t {};
    wasm_name_new_from_string_nt(&message, "inner");
    innerTrap = wasm_trap_new(currentStore, &message);
    wasm_byte_vec_delete(&message);
    return innerTrap;
}

/// The outer host function: calls the guest's "inner" export, takes its trap, and absorbs it.
auto outer(wasm_val_vec_t const* /*args*/, wasm_val_vec_t* /*results*/) -> wasm_trap_t*
{
    auto none = wasm_val_vec_t WASM_EMPTY_VEC;
    nestedResult = wasm_func_call(innerExport, &none, &none);
    parkedInsideOuter = currentStore->context->parkedTrapCount();
    wasm_trap_delete(nestedResult);
    return nullptr;
}

} // namespace

TEST_CASE("Func.nestedTrapStaysNested", "[c-api][func]")
{
    auto* const engine = wasm_engine_new();
    auto* const store = wasm_store_new(engine);
    currentStore = store;
    auto* module = static_cast<wasm_module_t*>(nullptr);
    REQUIRE(isoline_module_new(engine, NestedModule.data(), NestedModule.size(), &module) == nullptr);
    auto* const type = wasm_functype_new_0_0();
    auto* const outerFunc = wasm_func_new(store, type, outer);
    auto* const innerFunc = wasm_func_new(store, type, inner);
    auto const imports = std::array<wasm_extern_t const*, 2> { wasm_func_as_extern_const(outerFunc),
                                                               wasm_func_as_extern_const(innerFunc) };
    auto* instance = static_cast<wasm_instance_t*>(nullptr);
    auto* trap = static_cast<wasm_trap_t*>(nullptr);
    REQUIRE(isoline_instance_new(store, module, imports.data(), imports.size(), &instance, &trap) == nullptr);
    auto exports = wasm_extern_vec_t {};
    wasm_instance_exports(instance, &exports);
    REQUIRE(exports.size == 2);
    innerExport = wasm_extern_as_func(exports.data[1]);
    auto none = wasm_val_vec_t WASM_EMPTY_VEC;
    // The nested call received the inner host function's own trap, and claimed it: nothing stays parked.
    CHECK(wasm_func_call(wasm_extern_as_func(exports.data[0]), &none, &none) == nullptr);
    CHECK(nestedResult == innerTrap);
    CHECK(parkedInsideOuter == 0);
    CHECK(store->context->parkedTrapCount() == 0);
    wasm_extern_vec_delete(&exports);
    wasm_instance_delete(instance);
    wasm_func_delete(innerFunc);
    wasm_func_delete(outerFunc);
    wasm_functype_delete(type);
    wasm_module_delete(module);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

TEST_CASE("Func.tokenClaimsItsTrapOnce", "[c-api][func]")
{
    auto* const engine = wasm_engine_new();
    auto* const store = wasm_store_new(engine);
    auto& context = *store->context;
    auto first = isoline::c::detail::TrapPtr { new wasm_trap_t { std::string_view { "first" } } };
    auto* const firstAddress = first.get();
    auto const firstToken = context.parkTrap(std::move(first));
    CHECK(firstToken != 0);
    CHECK(context.claimTrap(firstToken).get() == firstAddress);
    // A token, once claimed, claims nothing: not a trap parked after it.
    auto const secondToken =
        context.parkTrap(isoline::c::detail::TrapPtr { new wasm_trap_t { std::string_view { "second" } } });
    CHECK(secondToken != firstToken);
    CHECK(context.claimTrap(firstToken) == nullptr);
    CHECK(context.parkedTrapCount() == 1);
    CHECK(context.claimTrap(secondToken) != nullptr);
    CHECK(context.claimTrap(0) == nullptr);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}
