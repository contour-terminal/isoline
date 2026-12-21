// SPDX-License-Identifier: Apache-2.0
//
// wasm.h's tables, instance-free: made by the host, typed, read, written and grown. A refusal is quiet, as
// wasm.h has no channel for it (extern.h says why): NULL, false or 0.
#include <algorithm>
#include <cstdint>

#include <isoline/api/Roots.hpp>
#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/ExternAccess.hpp>
#include <isoline/c/detail/Handles.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/detail/Values.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;

wasm_table_t* wasm_table_new(wasm_store_t* store, wasm_tabletype_t const* type, wasm_ref_t* init)
{
    return detail::boundary(
        [&]() -> wasm_table_t* {
            auto table = detail::newTable(store, type, init);
            if (table)
                return table->release();
            isoline_error_delete(table.error());
            return nullptr;
        },
        [] { return static_cast<wasm_table_t*>(nullptr); });
}

wasm_tabletype_t* wasm_table_type(wasm_table_t const* table)
{
    return detail::boundary(
        [&]() -> wasm_tabletype_t* {
            auto* const type = wasm_extern_type(wasm_table_as_extern_const(table));
            return type == nullptr ? nullptr : wasm_externtype_as_tabletype(type);
        },
        [] { return static_cast<wasm_tabletype_t*>(nullptr); });
}

wasm_ref_t* wasm_table_get(wasm_table_t const* table, wasm_table_size_t index)
{
    return detail::boundary(
        [&]() -> wasm_ref_t* {
            auto const context = table == nullptr ? nullptr : detail::lockContext(table->context());
            if (context == nullptr)
                return nullptr;
            auto& store = context->store();
            // The handle a GC object is read as lives in this scope; the C reference roots its own.
            auto const scope = isoline::api::RootScope { store };
            auto const element = store.tableGet(table->handle(), index);
            if (!element)
                return nullptr;
            auto reference = detail::toCRef(*context, *element);
            if (reference)
                return *reference;
            isoline_error_delete(reference.error());
            return nullptr;
        },
        [] { return static_cast<wasm_ref_t*>(nullptr); });
}

bool wasm_table_set(wasm_table_t* table, wasm_table_size_t index, wasm_ref_t* ref)
{
    return detail::boundary(
        [&] {
            auto const context = table == nullptr ? nullptr : detail::lockContext(table->context());
            if (context == nullptr)
                return false;
            auto& store = context->store();
            auto const type = store.tableType(table->handle());
            if (!type)
                return false;
            auto const element = detail::toRef(*context, ref, type->element);
            if (!element)
            {
                isoline_error_delete(element.error());
                return false;
            }
            return store.tableSet(table->handle(), index, *element).has_value();
        },
        [] { return false; });
}

wasm_table_size_t wasm_table_size(wasm_table_t const* table)
{
    return detail::boundary(
        [&] {
            auto const size = detail::tableSize(table);
            if (size)
                // wasm.h's sizes are 32 bits; a table64 past them reads as the most it can say.
                return static_cast<wasm_table_size_t>(std::min<uint64_t>(*size, UINT32_MAX));
            isoline_error_delete(size.error());
            return wasm_table_size_t { 0 };
        },
        [] { return wasm_table_size_t { 0 }; });
}

bool wasm_table_grow(wasm_table_t* table, wasm_table_size_t delta, wasm_ref_t* init)
{
    return detail::boundary(
        [&] {
            auto const grown = detail::growTable(table, delta, init);
            if (grown)
                return true;
            isoline_error_delete(grown.error());
            return false;
        },
        [] { return false; });
}
