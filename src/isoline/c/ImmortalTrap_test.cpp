// SPDX-License-Identifier: Apache-2.0
//
// The immortal out-of-memory trap (detail::hostMemoryExhaustedTrap()) is handed out by every function that
// would return a trap and has no memory for one, so a callback may return it, and a caller may delete it,
// cast it to a reference or give it host info. None of that may free it or write to it: it is the
// process's, and the next out-of-memory call hands it out again. AddressSanitizer holds every path below to
// that, each reading the trap after it.
#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <string_view>
#include <tuple>

#include <isoline/c/detail/Func.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/detail/Trap.hpp>
#include <isoline/c/isoline.h>

namespace
{

using isoline::c::detail::hostMemoryExhaustedTrap;

/// Whether the immortal trap still says what it says.
auto immortalTrapIntact() -> bool
{
    auto message = wasm_message_t {};
    wasm_trap_message(hostMemoryExhaustedTrap(), &message);
    auto const intact =
        message.size > 0
        && std::string_view { message.data, message.size - 1 } == "the host ran out of memory"
        && wasm_trap_get_host_info(hostMemoryExhaustedTrap()) == nullptr
        && isoline_trap_failure(hostMemoryExhaustedTrap()) == ISOLINE_CALL_FAILURE_HOST_FAILURE;
    wasm_byte_vec_delete(&message);
    return intact;
}

/// A callback that returns the immortal trap, as one whose nested call ran out of memory passes it on.
auto ISOLINE_CALL returnsTheImmortalTrap(void* /*context*/,
                                         isoline_caller_t* /*caller*/,
                                         isoline_val_t const* /*arguments*/,
                                         size_t /*argumentCount*/,
                                         isoline_val_t* /*results*/,
                                         size_t /*resultCount*/) -> wasm_trap_t*
{
    return hostMemoryExhaustedTrap();
}

/// How often finalizer() ran.
int finalized = 0;

void finalizer(void* /*info*/)
{
    ++finalized;
}

/// A store and a function of it whose callback returns the immortal trap.
struct World
{
    World()
    {
        auto* const type = wasm_functype_new_0_0();
        REQUIRE(isoline_func_new(store, type, returnsTheImmortalTrap, nullptr, nullptr, &func) == nullptr);
        wasm_functype_delete(type);
    }
    World(World const&) = delete;
    World(World&&) = delete;
    World& operator=(World const&) = delete;
    World& operator=(World&&) = delete;
    ~World()
    {
        wasm_func_delete(func);
        wasm_store_delete(store);
        wasm_engine_delete(engine);
    }

    wasm_engine_t* engine = wasm_engine_new();
    wasm_store_t* store = wasm_store_new(engine);
    wasm_func_t* func = nullptr;
};

} // namespace

TEST_CASE("ImmortalTrap.survivesTheErrorThatHoldsIt", "[c-api][func]")
{
    auto const world = World {};
    // A caller that takes no trap gets an error of code CALL holding it; deleting the error leaves it be.
    auto* const error = isoline_func_call(world.func, nullptr, 0, nullptr, 0, nullptr);
    REQUIRE(isoline_error_code(error) == ISOLINE_ERROR_CALL);
    auto const* held = static_cast<wasm_trap_t const*>(nullptr);
    CHECK(isoline_error_trap(error, &held));
    CHECK(held == hostMemoryExhaustedTrap());
    isoline_error_delete(error);
    CHECK(immortalTrapIntact());
}

TEST_CASE("ImmortalTrap.survivesTheCallsThatReturnIt", "[c-api][func]")
{
    auto const world = World {};
    auto none = wasm_val_vec_t WASM_EMPTY_VEC;
    auto* const trap = wasm_func_call(world.func, &none, &none);
    CHECK(trap == hostMemoryExhaustedTrap());
    wasm_trap_delete(trap);
    auto* outTrap = static_cast<wasm_trap_t*>(nullptr);
    CHECK(isoline_func_call(world.func, nullptr, 0, nullptr, 0, &outTrap) == nullptr);
    CHECK(outTrap == hostMemoryExhaustedTrap());
    wasm_trap_delete(outTrap);
    CHECK(immortalTrapIntact());
}

TEST_CASE("ImmortalTrap.survivesTheSlotsReleasingIt", "[c-api][func]")
{
    auto const world = World {};
    auto& context = *world.store->context;
    {
        // Parked and never claimed: the outermost call's end releases it.
        auto const entry = isoline::c::detail::StoreContext::EntryScope { context };
        std::ignore = context.parkTrap(isoline::c::detail::TrapPtr { hostMemoryExhaustedTrap() });
    }
    CHECK(context.parkedTrapCount() == 0);
    CHECK(immortalTrapIntact());
}

TEST_CASE("ImmortalTrap.survivesTheReferenceFunctions", "[c-api][func]")
{
    auto* const reference = wasm_trap_as_ref(hostMemoryExhaustedTrap());
    REQUIRE(reference != nullptr);
    wasm_ref_delete(reference);
    CHECK(immortalTrapIntact());

    // Host info has nowhere to go on the process's trap: none is kept, and a finalizer runs at once.
    finalized = 0;
    wasm_ref_set_host_info(reference, &finalized);
    CHECK(wasm_ref_get_host_info(reference) == nullptr);
    wasm_ref_set_host_info_with_finalizer(reference, &finalized, finalizer);
    CHECK(finalized == 1);
    CHECK(wasm_ref_get_host_info(reference) == nullptr);
    wasm_trap_set_host_info_with_finalizer(hostMemoryExhaustedTrap(), &finalized, finalizer);
    CHECK(finalized == 2);
    CHECK(immortalTrapIntact());

    // A value holding it, deleted, leaves it be.
    auto value = wasm_val_t { .kind = WASM_EXTERNREF, .of = { .ref = reference } };
    wasm_val_delete(&value);
    CHECK(immortalTrapIntact());
}
