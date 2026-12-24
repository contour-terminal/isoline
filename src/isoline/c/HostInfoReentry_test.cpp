// SPDX-License-Identifier: Apache-2.0
//
// Finalizers that call into their store while the store is releasing what they were attached to: host info
// replaced by a finalizer that sets host info again (another key's, which grows the store's table, or its
// own), and a parked trap's or a held reference's finalizer that calls into the store while the store
// releases them. Each is a use after free or a lost finalizer unless the store finishes its own bookkeeping
// before any finalizer runs; AddressSanitizer holds the first, the counts the second.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <memory>
#include <span>
#include <string_view>
#include <tuple>

#include <isoline/c/detail/Refs.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/detail/Trap.hpp>
#include <isoline/c/isoline.h>

namespace
{

using isoline::c::detail::StoreContext;
using isoline::c::detail::TrapPtr;

/// What the finalizers below reach.
struct Reach
{
    wasm_store_t* store = nullptr;       ///< The store.
    wasm_func_t* self = nullptr;         ///< The function whose host info is replaced.
    wasm_func_t* other = nullptr;        ///< Another function of the store.
    wasm_func_t const* callee = nullptr; ///< What a finalizer calls into the store.
    std::array<int, 4> runs {};          ///< How often each finalizer ran.
};

Reach reach {};

/// A host function that returns nothing.
auto nothing(wasm_val_vec_t const* /*args*/, wasm_val_vec_t* /*results*/) -> wasm_trap_t*
{
    return nullptr;
}

/// A host function that returns a trap of its own.
auto trapping(wasm_val_vec_t const* /*args*/, wasm_val_vec_t* /*results*/) -> wasm_trap_t*
{
    auto message = wasm_message_t {};
    wasm_name_new_from_string_nt(&message, "nested");
    auto* const trap = wasm_trap_new(reach.store, &message);
    wasm_byte_vec_delete(&message);
    return trap;
}

void counted1(void* /*info*/)
{
    ++reach.runs[1];
}
void counted2(void* /*info*/)
{
    ++reach.runs[2];
}

/// Sets host info on another key of the store: a new row of its table, which may move the table.
void setsAnothersHostInfo(void* /*info*/)
{
    ++reach.runs[0];
    wasm_func_set_host_info_with_finalizer(reach.other, &reach, counted1);
}

/// Sets host info on its own key again.
void setsItsOwnHostInfo(void* /*info*/)
{
    ++reach.runs[0];
    wasm_func_set_host_info_with_finalizer(reach.self, &reach.runs[2], counted2);
}

/// Calls into the store: a host function that parks a trap of its own, which its caller claims.
void callsTheStore(void* /*info*/)
{
    ++reach.runs[0];
    auto none = wasm_val_vec_t WASM_EMPTY_VEC;
    wasm_trap_delete(wasm_func_call(reach.callee, &none, &none));
}

/// A store, a function type of no parameters and results, and two functions of it.
struct World
{
    World()
    {
        reach = Reach {};
        reach.store = store;
        reach.self = wasm_func_new(store, type, nothing);
        reach.other = wasm_func_new(store, type, nothing);
    }
    World(World const&) = delete;
    World(World&&) = delete;
    World& operator=(World const&) = delete;
    World& operator=(World&&) = delete;
    ~World()
    {
        wasm_func_delete(reach.self);
        wasm_func_delete(reach.other);
        wasm_functype_delete(type);
        if (store != nullptr)
            wasm_store_delete(store);
        wasm_engine_delete(engine);
    }

    /// Deletes the store, which runs the finalizers it holds.
    void deleteStore()
    {
        wasm_store_delete(store);
        store = nullptr;
    }

    wasm_engine_t* engine = wasm_engine_new();
    wasm_store_t* store = wasm_store_new(engine);
    wasm_functype_t* type = wasm_functype_new_0_0();
};

/// A trap of @p message whose host info is finalized by @p finalizer.
auto trapWith(std::string_view message, void (*finalizer)(void*)) -> TrapPtr
{
    auto trap = TrapPtr { new wasm_trap_t { message } };
    wasm_trap_set_host_info_with_finalizer(trap.get(), &reach, finalizer);
    return trap;
}

} // namespace

TEST_CASE("HostInfo.finalizerSetsAnotherKeysHostInfo", "[c-api][host-info]")
{
    auto world = World {};
    // The store's first host info: its table holds one row, so the next row moves it.
    wasm_func_set_host_info_with_finalizer(reach.self, &reach, setsAnothersHostInfo);
    wasm_func_set_host_info_with_finalizer(reach.self, &reach, counted2);
    CHECK(reach.runs[0] == 1);
    CHECK(wasm_func_get_host_info(reach.other) == &reach);
    CHECK(reach.runs[2] == 0);
    world.deleteStore();
    CHECK(reach.runs[0] == 1);
    CHECK(reach.runs[1] == 1);
    CHECK(reach.runs[2] == 1);
}

TEST_CASE("HostInfo.finalizerSetsItsOwnKeysHostInfo", "[c-api][host-info]")
{
    auto world = World {};
    wasm_func_set_host_info_with_finalizer(reach.self, &reach, setsItsOwnHostInfo);
    // Replacing it runs setsItsOwnHostInfo, which replaces this call's host info in turn: each finalizer
    // runs once, and the last host info set is the one kept.
    wasm_func_set_host_info_with_finalizer(reach.self, &reach, counted1);
    CHECK(reach.runs[0] == 1);
    CHECK(reach.runs[1] == 1);
    CHECK(wasm_func_get_host_info(reach.self) == &reach.runs[2]);
    world.deleteStore();
    CHECK(reach.runs[2] == 1);
}

TEST_CASE("HostInfo.parkedTrapFinalizerCallsTheStore", "[c-api][host-info]")
{
    auto world = World {};
    auto* const callee = wasm_func_new(world.store, world.type, trapping);
    reach.callee = callee;
    auto& context = *world.store->context;
    {
        auto const entry = StoreContext::EntryScope { context };
        // Two traps no call claims: the outermost call's end releases them, and the second one's finalizer
        // parks and claims a trap of its own meanwhile, which grows the slots being released.
        std::ignore = context.parkTrap(trapWith("first", counted1));
        std::ignore = context.parkTrap(trapWith("second", callsTheStore));
    }
    CHECK(reach.runs[0] == 1);
    CHECK(reach.runs[1] == 1);
    CHECK(context.parkedTrapCount() == 0);
    wasm_func_delete(callee);
}

TEST_CASE("HostInfo.heldReferenceFinalizerCallsTheStore", "[c-api][host-info]")
{
    auto world = World {};
    auto& context = *world.store->context;
    // A host function of three funcref results: its call holds them until the guest resolves them.
    auto results = std::array<wasm_valtype_t*, 3> { wasm_valtype_new_funcref(),
                                                    wasm_valtype_new_funcref(),
                                                    wasm_valtype_new_funcref() };
    auto params = wasm_valtype_vec_t {};
    wasm_valtype_vec_new_empty(&params);
    auto resultTypes = wasm_valtype_vec_t {};
    wasm_valtype_vec_new(&resultTypes, results.size(), results.data());
    auto* const threeType = wasm_functype_new(&params, &resultTypes);
    auto* const three = wasm_func_new(
        world.store, threeType, [](wasm_val_vec_t const* /*args*/, wasm_val_vec_t* out) -> wasm_trap_t* {
            for (auto& value: std::span { out->data, out->size })
                value = wasm_val_t { .kind = WASM_FUNCREF,
                                     .of = { .ref = wasm_func_as_ref(wasm_func_copy(reach.other)) } };
            return nullptr;
        });
    wasm_functype_delete(threeType);
    reach.callee = three;
    {
        auto const entry = StoreContext::EntryScope { context };
        auto* i31 = static_cast<wasm_ref_t*>(nullptr);
        REQUIRE(isoline_ref_i31_new(world.store, 1, &i31) == nullptr);
        context.holdUntilResolved(std::unique_ptr<wasm_ref_t> { i31 });
        REQUIRE(isoline_ref_i31_new(world.store, 2, &i31) == nullptr);
        // Its finalizer calls the store, whose host function holds three results while the store releases
        // these two: what is being released grows.
        wasm_ref_set_host_info_with_finalizer(i31, &reach, [](void* /*info*/) {
            ++reach.runs[0];
            auto none = wasm_val_vec_t WASM_EMPTY_VEC;
            auto values = std::array<wasm_val_t, 3> {};
            auto out = wasm_val_vec_t { .size = values.size(), .data = values.data() };
            wasm_trap_delete(wasm_func_call(reach.callee, &none, &out));
            for (auto& value: values)
                wasm_ref_delete(value.of.ref);
        });
        context.holdUntilResolved(std::unique_ptr<wasm_ref_t> { i31 });
        context.releaseResolved();
    }
    CHECK(reach.runs[0] == 1);
    wasm_func_delete(three);
}
