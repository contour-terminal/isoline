// SPDX-License-Identifier: Apache-2.0
//
// wasm.h's values and val.h's isoline_val_t: a value owns the reference it holds when it is of a reference
// kind, which deleting it deletes and copying it copies (a new handle to the same object).
#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Handles.hpp>
#include <isoline/c/detail/Vector.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;

void wasm_val_delete(wasm_val_t* value)
{
    detail::boundary(
        [&] {
            if (value != nullptr)
                detail::destroyElement<detail::ElementOwnership::Value>(*value);
        },
        [] {});
}

void wasm_val_copy(wasm_val_t* out, wasm_val_t const* value)
{
    detail::boundary(
        [&] {
            if (out != nullptr && value != nullptr)
                *out = detail::copyElement<detail::ElementOwnership::Value>(*value);
        },
        // Out of host memory, the copy holds no reference: a null of its kind.
        [&] {
            if (out != nullptr && value != nullptr)
            {
                *out = *value;
                if (detail::holdsReference(out->kind))
                    out->of.ref = nullptr;
            }
        });
}

void ISOLINE_CALL isoline_val_delete(isoline_val_t* value) noexcept
{
    if (value != nullptr && detail::holdsReference(value->kind))
    {
        delete value->of.ref;
        value->of.ref = nullptr;
    }
}
