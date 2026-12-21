// SPDX-License-Identifier: Apache-2.0
//
// wasm.h's host functions, minimally (plan P17a, Task 13): a callback over number values, no environment,
// and a trap it returns ends the call as the embedder's failure. Task 15 completes them.
#include <memory>
#include <vector>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/CallbackHostFunction.hpp>
#include <isoline/c/detail/Convert.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;

wasm_func_t* wasm_func_new(wasm_store_t* store, wasm_functype_t const* type, wasm_func_callback_t callback)
{
    return detail::boundary(
        [&]() -> wasm_func_t* {
            auto const context = store == nullptr ? nullptr : detail::lockContext(store->context);
            if (context == nullptr || type == nullptr || callback == nullptr)
                return nullptr;
            auto const functionType = detail::fromCType(*type);
            auto const host = std::make_shared<detail::CallbackHostFunction>(callback, functionType.results);
            auto function = context->store().define(functionType, host);
            if (!function)
                return nullptr;
            return std::make_unique<wasm_func_t>(context, *std::move(function)).release();
        },
        [] { return static_cast<wasm_func_t*>(nullptr); });
}
