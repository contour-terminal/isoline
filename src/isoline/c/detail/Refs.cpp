// SPDX-License-Identifier: Apache-2.0
//
// What each kind of wasm_ref_t answers to wasm.h's reference functions (wasm_ref_same(), the host info): the
// externs, instances and foreign objects of a store keep their host info in it, keyed per object, so copies
// share it; a held reference keeps it with its copies.
#include <isoline/c/detail/Refs.hpp>

#include <utility>
#include <variant>

#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/c/detail/Externs.hpp>
#include <isoline/c/detail/Instance.hpp>
#include <isoline/runtime/HostRoots.hpp>

namespace isoline::c::detail
{

namespace
{
    /// Whether @p one and @p other refer to the same store, alive or not.
    [[nodiscard]] auto sameStore(std::weak_ptr<StoreContext> const& one,
                                 std::weak_ptr<StoreContext> const& other) noexcept -> bool
    {
        return !one.owner_before(other) && !other.owner_before(one);
    }

    /// The host info of @p key in the store @p context; null once the store is deleted.
    [[nodiscard]] auto hostInfoIn(std::weak_ptr<StoreContext> const& context, HostInfoKey key) noexcept
        -> void*
    {
        auto const locked = lockContext(context);
        return locked == nullptr ? nullptr : locked->hostInfo(key);
    }

    /// Sets the host info of @p key in the store @p context; with the store deleted, @p finalizer runs now.
    void setHostInfoIn(std::weak_ptr<StoreContext> const& context,
                       HostInfoKey key,
                       void* info,
                       Finalizer finalizer)
    {
        if (auto const locked = lockContext(context); locked != nullptr)
            locked->setHostInfo(key, info, std::move(finalizer));
    }
} // namespace

auto HeldReference::make(StoreContext& context, runtime::Ref const& reference)
    -> std::expected<std::unique_ptr<HeldReference>, isoline_error_t*>
{
    auto state = std::make_shared<HeldReferenceState>();
    state->reference = reference;
    if (runtime::isObjectReference(reference))
    {
        // The handle the store handed out lives in a scope of the caller's (or the store's life); the C
        // reference owns a root of its own, so it outlives that scope and is released with it.
        auto root = context.store().own(reference);
        if (!root)
            return std::unexpected { makeError(root.error()) };
        state->reference = root->ref();
        state->root.emplace(*std::move(root));
    }
    return std::make_unique<HeldReference>(context.weak_from_this(), std::move(state));
}

auto HeldReference::isSame(wasm_ref_t const& other) const noexcept -> bool
{
    auto const* const held = dynamic_cast<HeldReference const*>(&other);
    if (held == nullptr)
        return false;
    if (held->_state == _state)
        return true;
    auto const& one = _state->reference;
    auto const& two = held->_state->reference;
    // An i31 is its value, of no store; anything else is the same only within one store.
    if (one.kind == runtime::RefKind::I31 || two.kind == runtime::RefKind::I31)
        return runtime::referencesEqual(one, two);
    if (!sameStore(_context, held->_context))
        return false;
    if (!runtime::isObjectReference(one) || !runtime::isObjectReference(two))
        return runtime::referencesEqual(one, two);
    // Two handles to one GC object differ: the store resolves both where the object lies now.
    auto const context = lockContext(_context);
    if (context == nullptr)
        return false;
    auto const same = context->store().sameReference(one, two);
    return same.has_value() && *same;
}

} // namespace isoline::c::detail

// --- wasm_foreign_t ----------------------------------------------------------------

auto wasm_foreign_t::hostInfo() const noexcept -> void*
{
    return isoline::c::detail::hostInfoIn(
        _context, { .kind = isoline::c::detail::HostInfoKey::Kind::Foreign, .address = _slot });
}

void wasm_foreign_t::setHostInfo(void* info, isoline::c::detail::Finalizer finalizer)
{
    isoline::c::detail::setHostInfoIn(
        _context,
        { .kind = isoline::c::detail::HostInfoKey::Kind::Foreign, .address = _slot },
        info,
        std::move(finalizer));
}

auto wasm_foreign_t::isSame(wasm_ref_t const& other) const noexcept -> bool
{
    auto const* const foreign = dynamic_cast<wasm_foreign_t const*>(&other);
    return foreign != nullptr && foreign->_slot == _slot
           && isoline::c::detail::sameStore(_context, foreign->_context);
}

// --- wasm_extern_t -----------------------------------------------------------------

auto wasm_extern_t::hostInfo() const noexcept -> void*
{
    return isoline::c::detail::hostInfoOf(this);
}

void wasm_extern_t::setHostInfo(void* info, isoline::c::detail::Finalizer finalizer)
{
    if (auto const context = isoline::c::detail::lockContext(_context); context != nullptr)
        context->setHostInfo(isoline::c::detail::hostInfoKeyOf(value()), info, std::move(finalizer));
}

auto wasm_extern_t::isSame(wasm_ref_t const& other) const noexcept -> bool
{
    auto const* const value = dynamic_cast<wasm_extern_t const*>(&other);
    return value != nullptr && isoline::c::detail::sameExtern(this, value);
}

auto wasm_extern_t::reference() const noexcept -> std::optional<isoline::runtime::Ref>
{
    auto const* const function = std::get_if<isoline::api::Function>(&value());
    if (function == nullptr)
        return std::nullopt;
    return isoline::runtime::Ref { .kind = isoline::runtime::RefKind::Func,
                                   .heap = { .kind = isoline::binary::AbstractHeapType::Func },
                                   .address = function->address() };
}

// --- wasm_instance_t ---------------------------------------------------------------

auto wasm_instance_t::hostInfo() const noexcept -> void*
{
    return isoline::c::detail::hostInfoIn(_context, hostInfoKey());
}

void wasm_instance_t::setHostInfo(void* info, isoline::c::detail::Finalizer finalizer)
{
    isoline::c::detail::setHostInfoIn(_context, hostInfoKey(), info, std::move(finalizer));
}

auto wasm_instance_t::isSame(wasm_ref_t const& other) const noexcept -> bool
{
    auto const* const instance = dynamic_cast<wasm_instance_t const*>(&other);
    return instance != nullptr && isoline::c::detail::sameStore(_context, instance->_context)
           && instance->hostInfoKey() == hostInfoKey();
}
