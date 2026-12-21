// SPDX-License-Identifier: Apache-2.0
//
// wasm.h's functions: host functions whose body is a callback, with or without an environment, their types,
// and calls. A refused call (an argument not of its type, a count not the type's, another store's value, a
// deleted store) is a trap of failure ISOLINE_CALL_FAILURE_ARGUMENT_MISMATCH, wasm.h's only channel; a v128
// is such a refusal, as wasm_val_t cannot hold one (isoline_func_call() can).
#include <memory>
#include <span>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Call.hpp>
#include <isoline/c/detail/CallbackHostFunction.hpp>
#include <isoline/c/detail/Convert.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/Func.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;

namespace
{

/// No function: what a function returns that cannot give one.
auto noFunc() noexcept -> wasm_func_t*
{
    return nullptr;
}

/// The function @p defined gives, or NULL, its error deleted.
auto funcOrNull(std::expected<std::unique_ptr<wasm_func_t>, isoline_error_t*> defined) noexcept
    -> wasm_func_t*
{
    if (defined)
        return defined->release();
    isoline_error_delete(defined.error());
    return nullptr;
}

/// The function type of @p func; null once its store is deleted.
auto typeOf(wasm_func_t const* func) noexcept -> isoline::binary::FuncType const*
{
    auto const context = func == nullptr ? nullptr : detail::lockContext(func->context());
    return context == nullptr ? nullptr : &func->handle().type();
}

} // namespace

wasm_func_t* wasm_func_new(wasm_store_t* store, wasm_functype_t const* type, wasm_func_callback_t callback)
{
    return detail::boundary(
        [&] {
            return funcOrNull(detail::defineCallback(
                store,
                type,
                callback == nullptr ? std::optional<detail::CallbackHostFunction::Body> {}
                                    : detail::CallbackHostFunction::WasmCallback { callback },
                detail::Finalizer { nullptr, nullptr }));
        },
        noFunc);
}

wasm_func_t* wasm_func_new_with_env(wasm_store_t* store,
                                    wasm_functype_t const* type,
                                    wasm_func_callback_with_env_t callback,
                                    void* env,
                                    void (*finalizer)(void*))
{
    return detail::boundary(
        [&] {
            // The finalizer runs once whatever happens: with the store, or at once when no function is made.
            auto owned = detail::Finalizer { finalizer, env };
            return funcOrNull(detail::defineCallback(
                store,
                type,
                callback == nullptr ? std::optional<detail::CallbackHostFunction::Body> {}
                                    : detail::CallbackHostFunction::WasmEnvCallback { callback, env },
                std::move(owned)));
        },
        noFunc);
}

wasm_functype_t* wasm_func_type(wasm_func_t const* func)
{
    return detail::boundary(
        [&]() -> wasm_functype_t* {
            auto const* const type = typeOf(func);
            return type == nullptr ? nullptr : detail::toCType(*type).release();
        },
        [] { return static_cast<wasm_functype_t*>(nullptr); });
}

size_t wasm_func_param_arity(wasm_func_t const* func)
{
    return detail::boundary(
        [&] {
            auto const* const type = typeOf(func);
            return type == nullptr ? size_t { 0 } : type->params.size();
        },
        [] { return size_t { 0 }; });
}

size_t wasm_func_result_arity(wasm_func_t const* func)
{
    return detail::boundary(
        [&] {
            auto const* const type = typeOf(func);
            return type == nullptr ? size_t { 0 } : type->results.size();
        },
        [] { return size_t { 0 }; });
}

wasm_trap_t* wasm_func_call(wasm_func_t const* func, wasm_val_vec_t const* args, wasm_val_vec_t* results)
{
    return detail::boundary(
        [&]() -> wasm_trap_t* {
            if (func == nullptr)
                return detail::trapOfRefusal(detail::newError(
                    ISOLINE_ERROR_INVALID_ARGUMENT, 0, "wasm_func_call: the function is NULL"));
            auto const context = detail::lockContext(func->context());
            if (context == nullptr)
                return detail::trapOfRefusal(
                    detail::newError(ISOLINE_ERROR_STORE_DELETED, 0, "store deleted"));
            auto const arguments = args == nullptr || args->data == nullptr
                                       ? std::span<wasm_val_t const> {}
                                       : std::span<wasm_val_t const> { args->data, args->size };
            auto const slots = results == nullptr || results->data == nullptr
                                   ? std::span<wasm_val_t> {}
                                   : std::span<wasm_val_t> { results->data, results->size };
            auto outcome = detail::callFunction(*context, *func, arguments, slots);
            if (outcome.refusal != nullptr)
                return detail::trapOfRefusal(outcome.refusal);
            return outcome.trap.release();
        },
        [] { return detail::hostMemoryExhaustedTrap(); });
}
