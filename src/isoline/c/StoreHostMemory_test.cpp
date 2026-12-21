// SPDX-License-Identifier: Apache-2.0
//
// What a C store holds of the host's memory, counted by the replaced operator new (tests/memory/
// AllocationCounter.cpp, whose replacement is the whole program's, hence this binary of its own).
#include <catch2/catch_test_macros.hpp>

#include <cstddef>

#include "AllocationCounter.hpp"
#include <isoline/c/detail/Handles.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/isoline.h>

using isoline::testing::allocationCounts;

namespace
{

/// A memory of one page in @p store.
auto newMemory(wasm_store_t* store) -> wasm_memory_t*
{
    auto const limits = wasm_limits_t { .min = 1, .max = wasm_limits_max_default };
    auto* const type = wasm_memorytype_new(&limits);
    auto* const memory = wasm_memory_new(store, type);
    wasm_memorytype_delete(type);
    return memory;
}

} // namespace

TEST_CASE("Store.contextStorageFreedAtDelete", "[c-api][host-memory]")
{
    auto* const engine = wasm_engine_new();
    REQUIRE(engine != nullptr);
    // Once through first, so that whatever a store sets up once per process is set up before the count.
    {
        auto* const store = wasm_store_new(engine);
        REQUIRE(store != nullptr);
        wasm_memory_delete(newMemory(store));
        wasm_store_delete(store);
    }

    auto const before = allocationCounts().liveBytes;
    auto* const store = wasm_store_new(engine);
    REQUIRE(store != nullptr);
    auto* const memory = newMemory(store);
    REQUIRE(memory != nullptr);
    wasm_store_delete(store);
    // The handle is all that is left: its own bytes and the context's control block, which its weak pointer
    // keeps, and no byte of the context itself, which it would keep had the context been made with
    // std::make_shared (one allocation, the control block's header and the context together).
    auto const retained = allocationCounts().liveBytes - before;
    CHECK(retained >= sizeof(wasm_memory_t));
    CHECK(retained - sizeof(wasm_memory_t) < sizeof(isoline::c::detail::StoreContext));
    wasm_memory_delete(memory);
    CHECK(allocationCounts().liveBytes == before);
    wasm_engine_delete(engine);
}
