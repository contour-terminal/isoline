// SPDX-License-Identifier: Apache-2.0
//
// What a wasm.h trap is (plan P17a, D2, D4): how a call ended, said once and shared by every copy of the
// trap, which is what makes two trap objects the same trap; and each object's own host info, as a module's.
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Roots.hpp>
#include <isoline/c/detail/Callback.hpp>
#include <isoline/c/detail/Handles.hpp>
#include <isoline/c/func.h>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::c::detail
{

class StoreContext;

/// How a call ended, as a trap says it: what every copy of one trap shares.
struct TrapState
{
    std::string message;                                                ///< The message, NUL-terminated.
    api::CallFailure callFailure = api::CallFailure::HostFailure;       ///< How the call ended, to C++.
    isoline_call_failure_t failure = ISOLINE_CALL_FAILURE_HOST_FAILURE; ///< How the call ended, to C.
    std::optional<runtime::Trap> trap {};                               ///< The trap: TRAP, INTERRUPTED.
    runtime::GrowthRecord refusedGrowth {};                             ///< The growths the call was refused.
    std::optional<api::UncaughtException> exception {};                 ///< The exception nobody caught.
    std::weak_ptr<StoreContext> context {}; ///< The store the exception's payload is of.
    /// The roots of the payload's GC objects, which keep them, and the handles the payload holds, valid for
    /// as long as the trap lives: the call's own handles end with the call.
    std::vector<api::OwnedRoot> payloadRoots {};
};

/// @p message, NUL-terminated as wasm.h's messages are: a terminator is added unless its last byte is one.
[[nodiscard]] inline auto terminated(std::string_view message) -> std::string
{
    auto text = std::string { message };
    if (text.empty() || text.back() != '\0')
        text.push_back('\0');
    return text;
}

} // namespace isoline::c::detail

/// wasm.h's trap: how a call ended, shared by every copy, and this object's own host info.
struct wasm_trap_t final: wasm_ref_t
{
  public:
    /// A trap of @p state.
    explicit wasm_trap_t(std::shared_ptr<isoline::c::detail::TrapState const> state) noexcept:
        _state { std::move(state) }
    {
    }

    /// A trap a host function makes (wasm_trap_new()): a host failure of @p message. Throws std::bad_alloc
    /// when the host has no memory for it.
    explicit wasm_trap_t(std::string_view message):
        _state { std::make_shared<isoline::c::detail::TrapState const>(
            isoline::c::detail::TrapState { .message = isoline::c::detail::terminated(message) }) }
    {
    }

    /// How the call ended.
    [[nodiscard]] auto state() const noexcept -> isoline::c::detail::TrapState const& { return *_state; }

    /// The message, its terminator included.
    [[nodiscard]] auto message() const noexcept -> std::string_view { return _state->message; }

    [[nodiscard]] auto hostInfo() const noexcept -> void* override { return _hostInfo; }
    /// Sets this object's host info; none is kept on the immortal trap, which is the process's, and @p
    /// finalizer then runs at once.
    void setHostInfo(void* info, isoline::c::detail::Finalizer finalizer) noexcept override
    {
        if (isoline::c::detail::isImmortal(this))
            return;
        _hostInfo = info;
        _finalizer = std::move(finalizer);
    }
    /// Whether @p other is this trap or a copy of it.
    [[nodiscard]] auto isSame(wasm_ref_t const& other) const noexcept -> bool override
    {
        auto const* const trap = dynamic_cast<wasm_trap_t const*>(&other);
        return trap != nullptr && trap->_state == _state;
    }

    /// A copy sharing the trap, with no host info of its own yet.
    [[nodiscard]] auto clone() const -> std::unique_ptr<isoline::c::detail::Object> override
    {
        return std::make_unique<wasm_trap_t>(_state);
    }

  private:
    std::shared_ptr<isoline::c::detail::TrapState const> _state;   ///< How the call ended, shared.
    void* _hostInfo = nullptr;                                     ///< This object's host info.
    isoline::c::detail::Finalizer _finalizer { nullptr, nullptr }; ///< Finalizes it.
};
