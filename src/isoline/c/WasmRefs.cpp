// SPDX-License-Identifier: Apache-2.0
//
// wasm.h's references (plan P17a, Task 14): what every reference shares (WASM_DECLARE_REF_BASE(ref): delete,
// copy, same, host info), the casts of every reference type to wasm_ref_t and back, which give the same
// object or NULL, and foreign objects, wasm.h's host objects, capped per store; and val.h's references:
// foreign objects made with their host info, what a reference refers to, and i31s.
#include <cstdint>
#include <memory>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/Instance.hpp>
#include <isoline/c/detail/Module.hpp>
#include <isoline/c/detail/Refs.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;

namespace
{

/// What a function returns that cannot give an object of type @p T.
template <typename T>
auto none() noexcept -> T*
{
    return nullptr;
}

/// The largest payload of an i31: its 31 bits.
constexpr auto MaxI31Payload = uint32_t { 0x7FFF'FFFF };

/// A foreign object of @p store, of no host info yet.
/// @return The object, owned by the caller; or the error it was refused with, owned by the caller.
auto newForeign(wasm_store_t* store) -> std::expected<std::unique_ptr<wasm_foreign_t>, isoline_error_t*>
{
    if (store == nullptr)
        return std::unexpected { detail::newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, "the store is NULL") };
    auto const context = detail::lockContext(store->context);
    if (context == nullptr)
        return std::unexpected { detail::newError(ISOLINE_ERROR_STORE_DELETED, 0, "the store is deleted") };
    // The cap first: a refusal allocates nothing.
    auto const slot = context->newForeignSlot();
    if (!slot)
        return std::unexpected { detail::newError(
            ISOLINE_ERROR_LIMIT_EXCEEDED,
            0,
            "the store's foreign objects are at their limit (ISOLINE_LIMIT_FOREIGN_OBJECTS)") };
    return std::make_unique<wasm_foreign_t>(context, *slot);
}

/// The heap of what @p reference refers to.
auto heapOf(isoline::runtime::Ref const& reference) noexcept -> isoline_heap_t
{
    using isoline::runtime::RefKind;
    switch (reference.kind)
    {
        case RefKind::Func: return ISOLINE_HEAP_FUNC;
        case RefKind::Extern: return ISOLINE_HEAP_EXTERN;
        case RefKind::Exn: return ISOLINE_HEAP_EXN;
        case RefKind::Struct: return ISOLINE_HEAP_STRUCT;
        case RefKind::Array: return ISOLINE_HEAP_ARRAY;
        case RefKind::I31: return ISOLINE_HEAP_I31;
        case RefKind::Null: break;
    }
    return ISOLINE_HEAP_NOT_REFERENCE;
}

} // namespace

// --- what every reference shares -----------------------------------------------------

void wasm_ref_delete(wasm_ref_t* ref)
{
    // The immortal trap, cast to a reference, stays the process's.
    detail::boundary([&] { detail::deleteObject(ref); }, [] {});
}

wasm_ref_t* wasm_ref_copy(wasm_ref_t const* ref)
{
    return detail::boundary([&] { return ref == nullptr ? nullptr : detail::cloneOf(*ref).release(); },
                            none<wasm_ref_t>);
}

bool wasm_ref_same(wasm_ref_t const* first, wasm_ref_t const* second)
{
    return detail::boundary([&] { return first != nullptr && second != nullptr && first->isSame(*second); },
                            [] { return false; });
}

void* wasm_ref_get_host_info(wasm_ref_t const* ref)
{
    return detail::boundary([&] { return ref == nullptr ? nullptr : ref->hostInfo(); }, none<void>);
}

void wasm_ref_set_host_info(wasm_ref_t* ref, void* info)
{
    detail::boundary(
        [&] {
            if (ref != nullptr)
                ref->setHostInfo(info, detail::Finalizer { nullptr, nullptr });
        },
        [] {});
}

void wasm_ref_set_host_info_with_finalizer(wasm_ref_t* ref, void* info, void (*finalizer)(void*))
{
    detail::boundary(
        [&] {
            // With nowhere to keep it (NULL, a deleted store, the immortal trap), the finalizer runs at once,
            // so that it runs once whatever happens.
            auto owned = detail::Finalizer { finalizer, info };
            if (ref != nullptr)
                ref->setHostInfo(info, std::move(owned));
        },
        [] {});
}

// --- the casts ----------------------------------------------------------------------

wasm_ref_t* wasm_trap_as_ref(wasm_trap_t* value)
{
    return detail::boundary([&]() -> wasm_ref_t* { return value; }, none<wasm_ref_t>);
}

wasm_trap_t* wasm_ref_as_trap(wasm_ref_t* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_trap_t*>(ref); }, none<wasm_trap_t>);
}

wasm_ref_t const* wasm_trap_as_ref_const(wasm_trap_t const* value)
{
    return detail::boundary([&]() -> wasm_ref_t const* { return value; }, none<wasm_ref_t const>);
}

wasm_trap_t const* wasm_ref_as_trap_const(wasm_ref_t const* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_trap_t const*>(ref); }, none<wasm_trap_t const>);
}

wasm_ref_t* wasm_foreign_as_ref(wasm_foreign_t* value)
{
    return detail::boundary([&]() -> wasm_ref_t* { return value; }, none<wasm_ref_t>);
}

wasm_foreign_t* wasm_ref_as_foreign(wasm_ref_t* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_foreign_t*>(ref); }, none<wasm_foreign_t>);
}

wasm_ref_t const* wasm_foreign_as_ref_const(wasm_foreign_t const* value)
{
    return detail::boundary([&]() -> wasm_ref_t const* { return value; }, none<wasm_ref_t const>);
}

wasm_foreign_t const* wasm_ref_as_foreign_const(wasm_ref_t const* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_foreign_t const*>(ref); },
                            none<wasm_foreign_t const>);
}

wasm_ref_t* wasm_module_as_ref(wasm_module_t* value)
{
    return detail::boundary([&]() -> wasm_ref_t* { return value; }, none<wasm_ref_t>);
}

wasm_module_t* wasm_ref_as_module(wasm_ref_t* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_module_t*>(ref); }, none<wasm_module_t>);
}

wasm_ref_t const* wasm_module_as_ref_const(wasm_module_t const* value)
{
    return detail::boundary([&]() -> wasm_ref_t const* { return value; }, none<wasm_ref_t const>);
}

wasm_module_t const* wasm_ref_as_module_const(wasm_ref_t const* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_module_t const*>(ref); },
                            none<wasm_module_t const>);
}

wasm_ref_t* wasm_func_as_ref(wasm_func_t* value)
{
    return detail::boundary([&]() -> wasm_ref_t* { return value; }, none<wasm_ref_t>);
}

wasm_func_t* wasm_ref_as_func(wasm_ref_t* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_func_t*>(ref); }, none<wasm_func_t>);
}

wasm_ref_t const* wasm_func_as_ref_const(wasm_func_t const* value)
{
    return detail::boundary([&]() -> wasm_ref_t const* { return value; }, none<wasm_ref_t const>);
}

wasm_func_t const* wasm_ref_as_func_const(wasm_ref_t const* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_func_t const*>(ref); }, none<wasm_func_t const>);
}

wasm_ref_t* wasm_global_as_ref(wasm_global_t* value)
{
    return detail::boundary([&]() -> wasm_ref_t* { return value; }, none<wasm_ref_t>);
}

wasm_global_t* wasm_ref_as_global(wasm_ref_t* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_global_t*>(ref); }, none<wasm_global_t>);
}

wasm_ref_t const* wasm_global_as_ref_const(wasm_global_t const* value)
{
    return detail::boundary([&]() -> wasm_ref_t const* { return value; }, none<wasm_ref_t const>);
}

wasm_global_t const* wasm_ref_as_global_const(wasm_ref_t const* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_global_t const*>(ref); },
                            none<wasm_global_t const>);
}

wasm_ref_t* wasm_table_as_ref(wasm_table_t* value)
{
    return detail::boundary([&]() -> wasm_ref_t* { return value; }, none<wasm_ref_t>);
}

wasm_table_t* wasm_ref_as_table(wasm_ref_t* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_table_t*>(ref); }, none<wasm_table_t>);
}

wasm_ref_t const* wasm_table_as_ref_const(wasm_table_t const* value)
{
    return detail::boundary([&]() -> wasm_ref_t const* { return value; }, none<wasm_ref_t const>);
}

wasm_table_t const* wasm_ref_as_table_const(wasm_ref_t const* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_table_t const*>(ref); }, none<wasm_table_t const>);
}

wasm_ref_t* wasm_memory_as_ref(wasm_memory_t* value)
{
    return detail::boundary([&]() -> wasm_ref_t* { return value; }, none<wasm_ref_t>);
}

wasm_memory_t* wasm_ref_as_memory(wasm_ref_t* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_memory_t*>(ref); }, none<wasm_memory_t>);
}

wasm_ref_t const* wasm_memory_as_ref_const(wasm_memory_t const* value)
{
    return detail::boundary([&]() -> wasm_ref_t const* { return value; }, none<wasm_ref_t const>);
}

wasm_memory_t const* wasm_ref_as_memory_const(wasm_ref_t const* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_memory_t const*>(ref); },
                            none<wasm_memory_t const>);
}

wasm_ref_t* wasm_extern_as_ref(wasm_extern_t* value)
{
    return detail::boundary([&]() -> wasm_ref_t* { return value; }, none<wasm_ref_t>);
}

wasm_extern_t* wasm_ref_as_extern(wasm_ref_t* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_extern_t*>(ref); }, none<wasm_extern_t>);
}

wasm_ref_t const* wasm_extern_as_ref_const(wasm_extern_t const* value)
{
    return detail::boundary([&]() -> wasm_ref_t const* { return value; }, none<wasm_ref_t const>);
}

wasm_extern_t const* wasm_ref_as_extern_const(wasm_ref_t const* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_extern_t const*>(ref); },
                            none<wasm_extern_t const>);
}

wasm_ref_t* wasm_instance_as_ref(wasm_instance_t* value)
{
    return detail::boundary([&]() -> wasm_ref_t* { return value; }, none<wasm_ref_t>);
}

wasm_instance_t* wasm_ref_as_instance(wasm_ref_t* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_instance_t*>(ref); }, none<wasm_instance_t>);
}

wasm_ref_t const* wasm_instance_as_ref_const(wasm_instance_t const* value)
{
    return detail::boundary([&]() -> wasm_ref_t const* { return value; }, none<wasm_ref_t const>);
}

wasm_instance_t const* wasm_ref_as_instance_const(wasm_ref_t const* ref)
{
    return detail::boundary([&] { return dynamic_cast<wasm_instance_t const*>(ref); },
                            none<wasm_instance_t const>);
}

// --- foreign objects -----------------------------------------------------------------

wasm_foreign_t* wasm_foreign_new(wasm_store_t* store)
{
    return detail::boundary(
        [&]() -> wasm_foreign_t* {
            auto foreign = newForeign(store);
            if (foreign)
                return foreign->release();
            isoline_error_delete(foreign.error());
            return nullptr;
        },
        none<wasm_foreign_t>);
}

void wasm_foreign_delete(wasm_foreign_t* foreign)
{
    detail::boundary([&] { delete foreign; }, [] {});
}

wasm_foreign_t* wasm_foreign_copy(wasm_foreign_t const* foreign)
{
    return detail::boundary(
        [&] { return foreign == nullptr ? nullptr : detail::cloneOf(*foreign).release(); },
        none<wasm_foreign_t>);
}

bool wasm_foreign_same(wasm_foreign_t const* first, wasm_foreign_t const* second)
{
    return detail::boundary([&] { return first != nullptr && second != nullptr && first->isSame(*second); },
                            [] { return false; });
}

void* wasm_foreign_get_host_info(wasm_foreign_t const* foreign)
{
    return detail::boundary([&] { return foreign == nullptr ? nullptr : foreign->hostInfo(); }, none<void>);
}

void wasm_foreign_set_host_info(wasm_foreign_t* foreign, void* info)
{
    detail::boundary(
        [&] {
            if (foreign != nullptr)
                foreign->setHostInfo(info, detail::Finalizer { nullptr, nullptr });
        },
        [] {});
}

void wasm_foreign_set_host_info_with_finalizer(wasm_foreign_t* foreign, void* info, void (*finalizer)(void*))
{
    detail::boundary(
        [&] {
            auto owned = detail::Finalizer { finalizer, info };
            if (foreign != nullptr)
                foreign->setHostInfo(info, std::move(owned));
        },
        [] {});
}

// --- val.h ----------------------------------------------------------------------------

isoline_error_t* ISOLINE_CALL isoline_foreign_new(wasm_store_t* store,
                                                  void* hostInfo,
                                                  void(ISOLINE_CALL* finalizer)(void*),
                                                  wasm_foreign_t** outForeign) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            // The finalizer runs once whatever happens: at once, when no object is made to keep it.
            auto owned = detail::Finalizer { finalizer, hostInfo };
            if (outForeign == nullptr)
                return detail::newError(
                    ISOLINE_ERROR_INVALID_ARGUMENT, 0, "isoline_foreign_new: outForeign is NULL");
            auto foreign = newForeign(store);
            if (!foreign)
                return foreign.error();
            (*foreign)->setHostInfo(hostInfo, std::move(owned));
            *outForeign = foreign->release();
            return nullptr;
        },
        [] { return detail::hostMemoryExhaustedError(); });
}

isoline_heap_t ISOLINE_CALL isoline_ref_heap(wasm_ref_t const* ref) noexcept
{
    auto const reference = ref == nullptr ? std::nullopt : ref->reference();
    return reference ? heapOf(*reference) : isoline_heap_t { ISOLINE_HEAP_NOT_REFERENCE };
}

isoline_error_t* ISOLINE_CALL isoline_ref_i31_new(wasm_store_t* store,
                                                  int32_t value,
                                                  wasm_ref_t** outRef) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (store == nullptr || outRef == nullptr)
                return detail::newError(
                    ISOLINE_ERROR_INVALID_ARGUMENT, 0, "isoline_ref_i31_new: an argument is NULL");
            auto const context = detail::lockContext(store->context);
            if (context == nullptr)
                return detail::newError(ISOLINE_ERROR_STORE_DELETED, 0, "the store is deleted");
            auto const reference =
                isoline::runtime::Ref { .kind = isoline::runtime::RefKind::I31,
                                        .heap = { .kind = isoline::binary::AbstractHeapType::Any },
                                        .address = static_cast<uint32_t>(value) & MaxI31Payload };
            auto made = detail::HeldReference::make(*context, reference);
            if (!made)
                return made.error();
            *outRef = made->release();
            return nullptr;
        },
        [] { return detail::hostMemoryExhaustedError(); });
}

bool ISOLINE_CALL isoline_ref_i31_value(wasm_ref_t const* ref, int32_t* outValue) noexcept
{
    auto const reference = ref == nullptr ? std::nullopt : ref->reference();
    if (!reference || reference->kind != isoline::runtime::RefKind::I31 || outValue == nullptr)
        return false;
    // i31.get_s: the 31 bits sign-extended.
    *outValue = static_cast<int32_t>(reference->address << 1U) >> 1U;
    return true;
}
