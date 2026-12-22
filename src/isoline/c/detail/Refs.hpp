// SPDX-License-Identifier: Apache-2.0
//
// The references a value may hold beside functions (plan P17a, Task 14): foreign objects, wasm.h's host
// objects (externref), and every other reference a guest hands the host: an exception, an i31, a GC object
// (a struct or an array) and a host object viewed by the any hierarchy.
//
// A foreign object lives in its store's foreign table, its address the slot (D2): slots are never reused and
// live until the store is deleted, capped by ISOLINE_LIMIT_FOREIGN_OBJECTS.
//
// A GC object is held as the C++ API holds it (isoline/api/Roots.hpp, docs/garbage-collection.md): a handle,
// never a heap offset, which a collection would move. Each C reference to one owns an api::OwnedRoot, shared
// by its copies, so the object lives while a C handle to it does, and every C handle is charged against
// ISOLINE_LIMIT_HOST_ROOTS; the root is released when the last copy is deleted, or with the store.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

#include <isoline/api/Roots.hpp>
#include <isoline/c/detail/Callback.hpp>
#include <isoline/c/detail/Handles.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/runtime/Value.hpp>

/// wasm.h's foreign object: a slot of its store's foreign table, held weakly as every store-bound handle is.
struct wasm_foreign_t final: wasm_ref_t
{
  public:
    /// @param context The store.
    /// @param slot Its slot in the store's foreign table.
    wasm_foreign_t(std::weak_ptr<isoline::c::detail::StoreContext> context, uint32_t slot) noexcept:
        _context { std::move(context) }, _slot { slot }
    {
    }

    /// Its slot: the address of the externref that refers to it.
    [[nodiscard]] auto slot() const noexcept -> uint32_t { return _slot; }

    [[nodiscard]] auto hostInfo() const noexcept -> void* override;
    void setHostInfo(void* info, isoline::c::detail::Finalizer finalizer) override;
    [[nodiscard]] auto isSame(wasm_ref_t const& other) const noexcept -> bool override;
    [[nodiscard]] auto owningStore() const noexcept
        -> std::weak_ptr<isoline::c::detail::StoreContext> const* override
    {
        return &_context;
    }
    /// The externref of its slot.
    [[nodiscard]] auto reference() const noexcept -> std::optional<isoline::runtime::Ref> override
    {
        return isoline::runtime::Ref { .kind = isoline::runtime::RefKind::Extern,
                                       .heap = { .kind = isoline::binary::AbstractHeapType::Extern },
                                       .address = _slot };
    }

    [[nodiscard]] auto clone() const -> std::unique_ptr<isoline::c::detail::Object> override
    {
        return std::make_unique<wasm_foreign_t>(_context, _slot);
    }

  private:
    std::weak_ptr<isoline::c::detail::StoreContext> _context; ///< The store, held weakly.
    uint32_t _slot;                                           ///< Its slot.
};

namespace isoline::c::detail
{

/// What every copy of a HeldReference shares: the reference, the root that keeps a GC object alive, and the
/// host info, finalized when the last copy is deleted.
struct HeldReferenceState
{
    runtime::Ref reference;                   ///< The reference; a GC object's is the root's handle.
    std::optional<api::OwnedRoot> root;       ///< The root of a GC object; none for anything else.
    void* hostInfo = nullptr;                 ///< The host info.
    Finalizer finalizer { nullptr, nullptr }; ///< Finalizes it.
};

/// A reference a guest handed the host that is no function and no foreign object: an exception, an i31, a
/// GC object, or a foreign object viewed by the any hierarchy (any.convert_extern).
class HeldReference final: public wasm_ref_t
{
  public:
    /// @param context The store it is of.
    /// @param state What it refers to, shared with its copies.
    HeldReference(std::weak_ptr<StoreContext> context, std::shared_ptr<HeldReferenceState> state) noexcept:
        _context { std::move(context) }, _state { std::move(state) }
    {
    }

    /// The C reference of @p reference, of @p context's store: a GC object rooted for as long as the
    /// reference or a copy of it lives.
    /// @param context The store, alive.
    /// @param reference An exception, an i31, a GC object's handle or a host object viewed by any.
    /// @return The reference, owned by the caller; the error the root was refused with (LIMIT_EXCEEDED past
    ///         ISOLINE_LIMIT_HOST_ROOTS), owned by the caller. Throws std::bad_alloc when the host has no
    ///         memory for it.
    [[nodiscard]] static auto make(StoreContext& context, runtime::Ref const& reference)
        -> std::expected<std::unique_ptr<HeldReference>, isoline_error_t*>;

    [[nodiscard]] auto hostInfo() const noexcept -> void* override { return _state->hostInfo; }
    void setHostInfo(void* info, Finalizer finalizer) noexcept override
    {
        _state->hostInfo = info;
        _state->finalizer = std::move(finalizer);
    }
    /// Whether @p other refers to the same object, as ref.eq finds it: the same i31 value, exception or
    /// GC object, however many handles were taken to it.
    [[nodiscard]] auto isSame(wasm_ref_t const& other) const noexcept -> bool override;
    [[nodiscard]] auto owningStore() const noexcept -> std::weak_ptr<StoreContext> const* override
    {
        return &_context;
    }
    [[nodiscard]] auto reference() const noexcept -> std::optional<runtime::Ref> override
    {
        return _state->reference;
    }

    [[nodiscard]] auto clone() const -> std::unique_ptr<Object> override
    {
        return std::make_unique<HeldReference>(_context, _state);
    }

  private:
    std::weak_ptr<StoreContext> _context;       ///< The store, held weakly.
    std::shared_ptr<HeldReferenceState> _state; ///< What it refers to, shared with its copies.
};

} // namespace isoline::c::detail
