// SPDX-License-Identifier: Apache-2.0
//
// wasm.h's memories, instance-free (a store's own, wasm_memory_new(), or an instance's export), refused once
// their store is deleted.
#include <algorithm>
#include <cstdint>
#include <memory>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Call.hpp>
#include <isoline/c/detail/Externs.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;

namespace
{

/// No memory: what a function returns that cannot give one.
auto noMemory() noexcept -> wasm_memory_t*
{
    return nullptr;
}

} // namespace

wasm_memory_t* wasm_memory_new(wasm_store_t* store, wasm_memorytype_t const* type)
{
    return detail::boundary(
        [&]() -> wasm_memory_t* {
            if (store == nullptr || type == nullptr || store->context->isDeleted())
                return nullptr;
            if (auto* const refused = detail::refuseReentry(*store->context, detail::Reentry::Define);
                refused != nullptr)
            {
                isoline_error_delete(refused);
                return nullptr;
            }
            auto memory = store->context->store().defineMemory(type->type());
            if (!memory)
                return nullptr;
            return std::make_unique<wasm_memory_t>(store->context, *std::move(memory)).release();
        },
        noMemory);
}

void wasm_memory_delete(wasm_memory_t* memory)
{
    detail::boundary([&] { delete memory; }, [] {});
}

wasm_memory_t* wasm_memory_copy(wasm_memory_t const* memory)
{
    return detail::boundary(
        [&]() -> wasm_memory_t* { return memory == nullptr ? nullptr : detail::cloneOf(*memory).release(); },
        noMemory);
}

bool wasm_memory_same(wasm_memory_t const* first, wasm_memory_t const* second)
{
    return detail::boundary([&] { return detail::sameExtern(first, second); }, [] { return false; });
}

void* wasm_memory_get_host_info(wasm_memory_t const* memory)
{
    return detail::boundary([&] { return detail::hostInfoOf(memory); },
                            [] { return static_cast<void*>(nullptr); });
}

void wasm_memory_set_host_info(wasm_memory_t* memory, void* info)
{
    detail::boundary([&] { detail::setHostInfoOf(memory, info, nullptr); }, [] {});
}

void wasm_memory_set_host_info_with_finalizer(wasm_memory_t* memory, void* info, void (*finalizer)(void*))
{
    detail::boundary([&] { detail::setHostInfoOf(memory, info, finalizer); }, [] {});
}

wasm_memory_pages_t wasm_memory_size(wasm_memory_t const* memory)
{
    return detail::boundary(
        [&]() -> wasm_memory_pages_t {
            auto const context = memory == nullptr ? nullptr : detail::lockContext(memory->context());
            if (context == nullptr)
                return 0;
            auto const size = context->store().memorySize(memory->handle());
            // wasm.h's pages are 32 bits; a memory64 past them reads as the most it can say.
            return size ? static_cast<wasm_memory_pages_t>(std::min<uint64_t>(size->pages, UINT32_MAX)) : 0;
        },
        [] { return wasm_memory_pages_t { 0 }; });
}

wasm_memorytype_t* wasm_memory_type(wasm_memory_t const* memory)
{
    return detail::boundary(
        [&]() -> wasm_memorytype_t* {
            auto* const type = wasm_extern_type(wasm_memory_as_extern_const(memory));
            return type == nullptr ? nullptr : wasm_externtype_as_memorytype(type);
        },
        [] { return static_cast<wasm_memorytype_t*>(nullptr); });
}

byte_t* wasm_memory_data(wasm_memory_t* memory)
{
    return detail::boundary(
        [&]() -> byte_t* {
            auto const context = memory == nullptr ? nullptr : detail::lockContext(memory->context());
            if (context == nullptr)
                return nullptr;
            // Valid until the memory next grows or the store is next called into; a shared memory has no
            // span.
            auto const view = context->store().memoryView(memory->handle());
            return view ? reinterpret_cast<byte_t*>(view->data()) : nullptr;
        },
        [] { return static_cast<byte_t*>(nullptr); });
}

size_t wasm_memory_data_size(wasm_memory_t const* memory)
{
    return detail::boundary(
        [&]() -> size_t {
            auto const context = memory == nullptr ? nullptr : detail::lockContext(memory->context());
            if (context == nullptr)
                return 0;
            auto const size = context->store().memorySize(memory->handle());
            return size ? static_cast<size_t>(size->bytes) : 0;
        },
        [] { return size_t { 0 }; });
}

bool wasm_memory_grow(wasm_memory_t* memory, wasm_memory_pages_t delta)
{
    return detail::boundary(
        [&] {
            auto* const error = isoline_memory_grow(memory, delta, nullptr);
            isoline_error_delete(error);
            return error == nullptr;
        },
        [] { return false; });
}
