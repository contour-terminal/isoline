// SPDX-License-Identifier: Apache-2.0
//
// A host function whose body is an embedder's callback (plan P17a, Task 15): wasm.h's, with or without an
// environment, or isoline_func_new()'s, which takes isoline_val_t and reaches its caller.
//
// The guest's arguments become C values, borrowed by the callback; its results, of their kinds and zero until
// it writes them, become values again, and one not of its type ends the call as HostFailure{ResultMismatch}.
// A trap the callback returns is parked in the store (StoreContext::parkTrap()) and the host function ends
// with HostFailure{Embedder, code = its token}, so the call that sees that failure hands its caller the same
// trap (D4). The environment's finalizer runs once, when the host function is destroyed: with the store, or
// at once when it is never defined.
#pragma once

#include <expected>
#include <memory>
#include <span>
#include <variant>

#include <isoline/api/Types.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/c/detail/Callback.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/isoline.h>

/// The caller of a host function (func.h): its host context and its store, for the one call.
struct isoline_caller_t
{
    isoline::api::HostContext* host;           ///< The host function's context.
    isoline::c::detail::StoreContext* context; ///< The store it runs in.
};

namespace isoline::c::detail
{

/// A host function that calls an embedder's callback.
class CallbackHostFunction final: public api::IHostFunction
{
  public:
    /// wasm.h's callback, of no environment (wasm_func_new()).
    struct WasmCallback
    {
        wasm_func_callback_t function; ///< The callback.
    };

    /// wasm.h's callback with an environment (wasm_func_new_with_env()).
    struct WasmEnvCallback
    {
        wasm_func_callback_with_env_t function; ///< The callback.
        void* env;                              ///< Its environment.
    };

    /// func.h's callback (isoline_func_new()).
    struct IsolineCallback
    {
        isoline_func_callback_t function; ///< The callback.
        void* context;                    ///< Its context.
    };

    /// The callback, of one of the three shapes.
    using Body = std::variant<WasmCallback, WasmEnvCallback, IsolineCallback>;

    /// @param store The store it is defined in.
    /// @param type Its type.
    /// @param body The callback, not null.
    /// @param finalizer Finalizes the callback's environment when the host function is destroyed.
    CallbackHostFunction(std::weak_ptr<StoreContext> store,
                         binary::FuncType type,
                         Body body,
                         Finalizer finalizer) noexcept:
        _store { std::move(store) },
        _type { std::move(type) },
        _body { body },
        _finalizer { std::move(finalizer) }
    {
    }

    [[nodiscard]] auto call(api::HostContext& host,
                            std::span<api::Value const> args,
                            std::span<api::Value> results) noexcept
        -> std::expected<void, api::Abrupt> override;

  private:
    /// The call, with C values of type @p CValue: wasm_val_t or isoline_val_t.
    template <typename CValue>
    [[nodiscard]] auto callWith(StoreContext& context,
                                api::HostContext& host,
                                std::span<api::Value const> args,
                                std::span<api::Value> results) const -> std::expected<void, api::Abrupt>;

    std::weak_ptr<StoreContext> _store; ///< The store it is defined in.
    binary::FuncType _type;             ///< Its type.
    Body _body;                         ///< The callback.
    Finalizer _finalizer;               ///< Finalizes the callback's environment.
};

} // namespace isoline::c::detail
