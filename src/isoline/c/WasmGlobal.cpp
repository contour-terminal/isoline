// SPDX-License-Identifier: Apache-2.0
//
// wasm.h's globals, instance-free: made by the host, typed, read and written. A refusal is quiet, as wasm.h
// has no channel for it (extern.h says why): NULL, no effect, or a value of kind ISOLINE_VALKIND_INVALID.
#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/ExternAccess.hpp>
#include <isoline/c/detail/Handles.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;

namespace
{

/// What wasm_global_get() writes when it has no value to give.
void invalidValue(wasm_val_t* out) noexcept
{
    if (out != nullptr)
        *out = wasm_val_t { .kind = ISOLINE_VALKIND_INVALID, .of = { .i64 = 0 } };
}

} // namespace

wasm_global_t* wasm_global_new(wasm_store_t* store, wasm_globaltype_t const* type, wasm_val_t const* value)
{
    return detail::boundary(
        [&]() -> wasm_global_t* {
            auto global = detail::newGlobal(store, type, value);
            if (global)
                return global->release();
            isoline_error_delete(global.error());
            return nullptr;
        },
        [] { return static_cast<wasm_global_t*>(nullptr); });
}

wasm_globaltype_t* wasm_global_type(wasm_global_t const* global)
{
    return detail::boundary(
        [&]() -> wasm_globaltype_t* {
            auto* const type = wasm_extern_type(wasm_global_as_extern_const(global));
            return type == nullptr ? nullptr : wasm_externtype_as_globaltype(type);
        },
        [] { return static_cast<wasm_globaltype_t*>(nullptr); });
}

void wasm_global_get(wasm_global_t const* global, wasm_val_t* out)
{
    detail::boundary(
        [&] {
            if (out == nullptr)
                return;
            auto* const error = detail::getGlobal(global, *out);
            if (error == nullptr)
                return;
            isoline_error_delete(error);
            invalidValue(out);
        },
        [&] { invalidValue(out); });
}

void wasm_global_set(wasm_global_t* global, wasm_val_t const* value)
{
    detail::boundary([&] { isoline_error_delete(detail::setGlobal(global, value)); }, [] {});
}
