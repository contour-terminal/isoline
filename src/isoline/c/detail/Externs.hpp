// SPDX-License-Identifier: Apache-2.0
//
// What every extern of a store shares, whatever its kind (wasm.h's WASM_DECLARE_REF_BASE family): copies,
// identity, and host info kept by the store per object (plan P17a, D2), so that copies share it.
#pragma once

#include <memory>

#include <isoline/c/detail/Callback.hpp>
#include <isoline/c/detail/Handles.hpp>
#include <isoline/c/detail/StoreContext.hpp>

namespace isoline::c::detail
{

/// Whether @p first and @p second are the same object of the same store; false when either is null.
[[nodiscard]] inline auto sameExtern(wasm_extern_t const* first, wasm_extern_t const* second) noexcept -> bool
{
    if (first == nullptr || second == nullptr)
        return false;
    auto const& one = first->context();
    auto const& other = second->context();
    auto const sameStore = !one.owner_before(other) && !other.owner_before(one);
    return sameStore && hostInfoKeyOf(first->value()) == hostInfoKeyOf(second->value());
}

/// The host info of @p value; null for none, for null, and once its store is deleted.
[[nodiscard]] inline auto hostInfoOf(wasm_extern_t const* value) noexcept -> void*
{
    auto const context = value == nullptr ? nullptr : lockContext(value->context());
    return context == nullptr ? nullptr : context->hostInfo(hostInfoKeyOf(value->value()));
}

/// Sets the host info of @p value to @p info, finalized by @p finalizer. When there is nowhere to keep it (a
/// null extern, a deleted store) or the host has no memory to record it, the finalizer runs at once, so that
/// it runs once whatever happens. Throws std::bad_alloc when the host has no memory to record it.
inline void setHostInfoOf(wasm_extern_t* value, void* info, Finalizer::Function finalizer)
{
    auto owned = Finalizer { finalizer, info };
    auto const context = value == nullptr ? nullptr : lockContext(value->context());
    if (context == nullptr)
        return;
    // Out of host memory, setHostInfo() throws having run the finalizer, and the boundary reports nothing.
    context->setHostInfo(hostInfoKeyOf(value->value()), info, std::move(owned));
}

} // namespace isoline::c::detail
