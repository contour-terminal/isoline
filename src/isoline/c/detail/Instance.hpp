// SPDX-License-Identifier: Apache-2.0
//
// What wasm.h's instances and traps are, and the externs a store's handles become in C.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include <isoline/api/Extern.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/c/detail/Handles.hpp>
#include <isoline/c/detail/Object.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/isoline.h>

namespace isoline::c::detail
{

/// The C extern of @p value, of its kind's final type (wasm_func_t, …, isoline_tag_t).
/// @param context The store @p value is of.
/// @param value The extern.
/// @return The extern, owned by the caller. Throws std::bad_alloc when the host has no memory for it.
[[nodiscard]] auto makeExtern(std::weak_ptr<StoreContext> const& context, api::Extern const& value)
    -> std::unique_ptr<wasm_extern_t>;

} // namespace isoline::c::detail

/// wasm.h's instance: the C++ instance, the module it was made of (its exports' count), and the serial its
/// host info is keyed by within its store.
struct wasm_instance_t final: wasm_ref_t
{
  public:
    /// @param context The store.
    /// @param instance The instance, of that store.
    /// @param module The module it was made of.
    /// @param serial Its serial within the store (StoreContext::nextInstanceSerial()).
    wasm_instance_t(std::weak_ptr<isoline::c::detail::StoreContext> context,
                    isoline::api::Instance instance,
                    isoline::api::Module const& module,
                    uint64_t serial) noexcept:
        _context { std::move(context) },
        _instance { std::move(instance) },
        _module { module },
        _serial { serial }
    {
    }

    /// The store, held weakly.
    [[nodiscard]] auto context() const noexcept -> std::weak_ptr<isoline::c::detail::StoreContext> const&
    {
        return _context;
    }
    /// The instance.
    [[nodiscard]] auto instance() const noexcept -> isoline::api::Instance const& { return _instance; }
    /// The module it was made of.
    [[nodiscard]] auto module() const noexcept -> isoline::api::Module const& { return _module; }
    /// The key of its host info, shared by every copy.
    [[nodiscard]] auto hostInfoKey() const noexcept -> isoline::c::detail::HostInfoKey
    {
        return { .kind = isoline::c::detail::HostInfoKey::Kind::Instance, .address = _serial };
    }

    [[nodiscard]] auto hostInfo() const noexcept -> void* override;
    void setHostInfo(void* info, isoline::c::detail::Finalizer finalizer) override;
    [[nodiscard]] auto isSame(wasm_ref_t const& other) const noexcept -> bool override;
    [[nodiscard]] auto owningStore() const noexcept
        -> std::weak_ptr<isoline::c::detail::StoreContext> const* override
    {
        return &_context;
    }

    [[nodiscard]] auto clone() const -> std::unique_ptr<isoline::c::detail::Object> override
    {
        return std::make_unique<wasm_instance_t>(_context, _instance, _module, _serial);
    }

  private:
    std::weak_ptr<isoline::c::detail::StoreContext> _context; ///< The store, held weakly.
    isoline::api::Instance _instance;                         ///< The instance.
    isoline::api::Module _module;                             ///< The module it was made of.
    uint64_t _serial;                                         ///< Its serial within the store.
};

/// wasm.h's trap: its message, NUL-terminated as wasm.h's messages are, shared by every copy (what makes two
/// trap objects the same trap), and this object's own host info, as a module's. Task 15 gives it the call
/// failure.
struct wasm_trap_t final: wasm_ref_t
{
  public:
    /// @param message The message's bytes, its terminator included or not; one is added when it is not.
    explicit wasm_trap_t(std::string_view message): _message { std::make_shared<std::string>(message) }
    {
        if (_message->empty() || _message->back() != '\0')
            _message->push_back('\0');
    }

    /// The message, its terminator included.
    [[nodiscard]] auto message() const noexcept -> std::string_view { return *_message; }

    [[nodiscard]] auto hostInfo() const noexcept -> void* override { return _hostInfo; }
    void setHostInfo(void* info, isoline::c::detail::Finalizer finalizer) noexcept override
    {
        _hostInfo = info;
        _finalizer = std::move(finalizer);
    }
    /// Whether @p other is this trap or a copy of it.
    [[nodiscard]] auto isSame(wasm_ref_t const& other) const noexcept -> bool override
    {
        auto const* const trap = dynamic_cast<wasm_trap_t const*>(&other);
        return trap != nullptr && trap->_message == _message;
    }

    /// A copy sharing the trap, with no host info of its own yet.
    [[nodiscard]] auto clone() const -> std::unique_ptr<isoline::c::detail::Object> override
    {
        return std::unique_ptr<wasm_trap_t> { new wasm_trap_t { _message } };
    }

  private:
    explicit wasm_trap_t(std::shared_ptr<std::string> message) noexcept: _message { std::move(message) } {}

    std::shared_ptr<std::string> _message;                         ///< The message, NUL-terminated.
    void* _hostInfo = nullptr;                                     ///< This object's host info.
    isoline::c::detail::Finalizer _finalizer { nullptr, nullptr }; ///< Finalizes it.
};
