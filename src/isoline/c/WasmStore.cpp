// SPDX-License-Identifier: Apache-2.0
//
// wasm.h's stores: a store of its engine's limits, ended at wasm_store_delete() whatever still refers into it
// (plan P17a, D3).
#include <memory>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;

wasm_store_t* wasm_store_new(wasm_engine_t* engine)
{
    return detail::boundary(
        [&]() -> wasm_store_t* {
            auto* store = static_cast<wasm_store_t*>(nullptr);
            // wasm.h has no channel for why a store is refused.
            isoline_error_delete(isoline_store_new(engine, nullptr, &store));
            return store;
        },
        [] { return static_cast<wasm_store_t*>(nullptr); });
}

void wasm_store_delete(wasm_store_t* store)
{
    detail::boundary(
        [&] {
            if (store == nullptr)
                return;
            // Every later entry is refused; the context ends with the last call holding it, here unless a
            // call into the store is in progress.
            store->context->markDeleted();
            delete store;
        },
        [] {});
}
