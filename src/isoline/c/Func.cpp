// SPDX-License-Identifier: Apache-2.0
//
// func.h: host functions over isoline_val_t that reach their caller, calls that report why they were refused,
// and traps that say how a call ended: its failure, its code, the growths it was refused and the exception
// nobody caught.
#include <isoline/c/detail/Func.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <ranges>
#include <span>
#include <variant>
#include <vector>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Call.hpp>
#include <isoline/c/detail/Convert.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/detail/Trap.hpp>
#include <isoline/c/detail/TrapRows.hpp>
#include <isoline/c/detail/Values.hpp>
#include <isoline/c/detail/Vector.hpp>

namespace isoline::c::detail
{

namespace
{
    /// The immortal trap, made while the host has memory; null only if it had none before main() ran.
    [[nodiscard]] auto makeImmortalTrap() noexcept -> wasm_trap_t*
    {
        return boundary([] { return std::make_unique<wasm_trap_t>("the host ran out of memory").release(); },
                        [] { return static_cast<wasm_trap_t*>(nullptr); });
    }

    /// The immortal trap, made before main() runs, while the host has memory, and never destroyed: a trap
    /// handed out may outlive every static.
    auto* const immortalTrap = makeImmortalTrap();
} // namespace

auto hostMemoryExhaustedTrap() noexcept -> wasm_trap_t*
{
    return immortalTrap;
}

auto isImmortal(Object const* object) noexcept -> bool
{
    return object != nullptr && object == static_cast<Object const*>(immortalTrap);
}

auto defineCallback(wasm_store_t* store,
                    wasm_functype_t const* type,
                    std::optional<CallbackHostFunction::Body> body,
                    Finalizer finalizer) -> std::expected<std::unique_ptr<wasm_func_t>, isoline_error_t*>
{
    if (store == nullptr || type == nullptr || !body)
        return std::unexpected { newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, "an argument is NULL") };
    auto const context = lockContext(store->context);
    if (context == nullptr)
        return std::unexpected { newError(ISOLINE_ERROR_STORE_DELETED, 0, "the store is deleted") };
    if (auto* const refused = refuseReentry(*context, Reentry::Define); refused != nullptr)
        return std::unexpected { refused };
    auto const functionType = fromCType(*type);
    auto const host =
        std::make_shared<CallbackHostFunction>(context, functionType, *body, std::move(finalizer));
    auto function = context->store().define(functionType, host);
    if (!function)
        return std::unexpected { makeError(function.error()) };
    return std::make_unique<wasm_func_t>(context, *std::move(function));
}

} // namespace isoline::c::detail

namespace detail = isoline::c::detail;

namespace
{

/// An INVALID_ARGUMENT error saying @p message.
auto invalid(std::string_view message) noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, message);
}

/// Calls @p func of @p context's store, as isoline_func_call() says.
auto callInto(detail::StoreContext& context,
              wasm_func_t const& func,
              isoline_val_t const* arguments,
              size_t argumentCount,
              isoline_val_t* results,
              size_t resultCount,
              wasm_trap_t** outTrap) -> isoline_error_t*
{
    if ((arguments == nullptr && argumentCount != 0) || (results == nullptr && resultCount != 0))
        return invalid("a value array is NULL with a nonzero count");
    if (outTrap != nullptr)
        *outTrap = nullptr;
    auto const args = argumentCount == 0 ? std::span<isoline_val_t const> {}
                                         : std::span<isoline_val_t const> { arguments, argumentCount };
    auto const slots =
        resultCount == 0 ? std::span<isoline_val_t> {} : std::span<isoline_val_t> { results, resultCount };
    auto outcome = detail::callFunction(context, func, args, slots);
    if (outcome.refusal != nullptr)
        return outcome.refusal;
    if (outcome.trap == nullptr)
        return nullptr;
    if (outTrap != nullptr)
    {
        *outTrap = outcome.trap.release();
        return nullptr;
    }
    return detail::errorOfTrap(std::move(outcome.trap));
}

/// The C constant of @p refusal.
auto toCRefusal(isoline::runtime::Refusal refusal) noexcept -> isoline_refusal_t
{
    return detail::RefusalRows[static_cast<std::size_t>(refusal)].cRefusal;
}

} // namespace

isoline_error_t* ISOLINE_CALL isoline_func_new(wasm_store_t* store,
                                               wasm_functype_t const* type,
                                               isoline_func_callback_t callback,
                                               void* context,
                                               void(ISOLINE_CALL* finalizer)(void*),
                                               wasm_func_t** outFunc) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            // The finalizer runs once whatever happens: with the store, or at once when no function is made.
            auto owned = detail::Finalizer { finalizer, context };
            if (outFunc == nullptr)
                return invalid("isoline_func_new: outFunc is NULL");
            auto defined = detail::defineCallback(
                store,
                type,
                callback == nullptr ? std::optional<detail::CallbackHostFunction::Body> {}
                                    : detail::CallbackHostFunction::IsolineCallback { callback, context },
                std::move(owned));
            if (!defined)
                return defined.error();
            *outFunc = defined->release();
            return nullptr;
        },
        [] { return detail::hostMemoryExhaustedError(); });
}

isoline_error_t* ISOLINE_CALL isoline_func_call(wasm_func_t const* func,
                                                isoline_val_t const* arguments,
                                                size_t argumentCount,
                                                isoline_val_t* results,
                                                size_t resultCount,
                                                wasm_trap_t** outTrap) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (func == nullptr)
                return invalid("isoline_func_call: the function is NULL");
            auto const context = detail::lockContext(func->context());
            if (context == nullptr)
                return detail::newError(ISOLINE_ERROR_STORE_DELETED, 0, "the function's store is deleted");
            return callInto(*context, *func, arguments, argumentCount, results, resultCount, outTrap);
        },
        [] { return detail::hostMemoryExhaustedError(); });
}

isoline_error_t* ISOLINE_CALL isoline_caller_invoke(isoline_caller_t* caller,
                                                    wasm_func_t const* func,
                                                    isoline_val_t const* arguments,
                                                    size_t argumentCount,
                                                    isoline_val_t* results,
                                                    size_t resultCount,
                                                    wasm_trap_t** outTrap) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (caller == nullptr || func == nullptr)
                return invalid("isoline_caller_invoke: an argument is NULL");
            if (func->context().lock().get() != caller->context)
                return detail::newError(ISOLINE_ERROR_FOREIGN_STORE, 0, "the function is another store's");
            auto const context = detail::lockContext(func->context());
            if (context == nullptr)
                return detail::newError(ISOLINE_ERROR_STORE_DELETED, 0, "the caller's store is deleted");
            return callInto(*context, *func, arguments, argumentCount, results, resultCount, outTrap);
        },
        [] { return detail::hostMemoryExhaustedError(); });
}

isoline_error_t* ISOLINE_CALL isoline_caller_memory(isoline_caller_t* caller,
                                                    uint32_t index,
                                                    uint8_t** outData,
                                                    size_t* outSize) noexcept
{
    if (caller == nullptr || outData == nullptr || outSize == nullptr)
        return invalid("isoline_caller_memory: an argument is NULL");
    auto const memory = caller->host->callerMemory(index);
    if (!memory)
        return detail::newError(ISOLINE_ERROR_OUT_OF_BOUNDS,
                                0,
                                "the caller has no such memory (or is no instance, or the memory is shared)");
    *outData = reinterpret_cast<uint8_t*>(memory->data());
    *outSize = memory->size();
    return nullptr;
}

wasm_trap_t* ISOLINE_CALL isoline_trap_new_host_trap(wasm_store_t* store, uint32_t subject) noexcept
{
    return detail::boundary(
        [&]() -> wasm_trap_t* {
            if (store == nullptr)
                return nullptr;
            auto const trap =
                isoline::runtime::Trap { isoline::runtime::TrapCode::HostTrap, int64_t { subject } };
            auto state =
                detail::TrapState { .message = detail::terminated(isoline::runtime::specMessage(trap)),
                                    .callFailure = isoline::api::CallFailure::Trap,
                                    .failure = ISOLINE_CALL_FAILURE_TRAP,
                                    .trap = trap };
            return std::make_unique<wasm_trap_t>(std::make_shared<detail::TrapState const>(std::move(state)))
                .release();
        },
        [] { return static_cast<wasm_trap_t*>(nullptr); });
}

isoline_call_failure_t ISOLINE_CALL isoline_trap_failure(wasm_trap_t const* trap) noexcept
{
    return trap == nullptr ? isoline_call_failure_t { ISOLINE_CALL_FAILURE_INVALID } : trap->state().failure;
}

bool ISOLINE_CALL isoline_trap_code(wasm_trap_t const* trap,
                                    isoline_trap_code_t* outCode,
                                    uint32_t* outSubject) noexcept
{
    if (trap == nullptr || outCode == nullptr || !trap->state().trap)
        return false;
    auto const& code = *trap->state().trap;
    *outCode = detail::TrapCodeRows[static_cast<std::size_t>(code.code)].cCode;
    if (outSubject != nullptr)
        *outSubject = code.subject && *code.subject >= 0 && *code.subject <= int64_t { UINT32_MAX }
                          ? static_cast<uint32_t>(*code.subject)
                          : UINT32_MAX;
    return true;
}

bool ISOLINE_CALL isoline_trap_refused_growth(wasm_trap_t const* trap,
                                              isoline_refusal_t* outMemory,
                                              isoline_refusal_t* outTable) noexcept
{
    if (trap == nullptr)
        return false;
    auto const& refused = trap->state().refusedGrowth;
    auto const memory = refused.memory();
    auto const table = refused.table();
    if (memory && outMemory != nullptr)
        *outMemory = toCRefusal(*memory);
    if (table && outTable != nullptr)
        *outTable = toCRefusal(*table);
    return memory.has_value() || table.has_value();
}

bool ISOLINE_CALL isoline_trap_exception(wasm_trap_t const* trap,
                                         uint32_t* outTag,
                                         isoline_val_t* payload,
                                         size_t payloadCapacity,
                                         size_t* outPayloadCount) noexcept
{
    return detail::boundary(
        [&] {
            if (trap == nullptr || !trap->state().exception || (payload == nullptr && payloadCapacity != 0))
                return false;
            auto const context = detail::lockContext(trap->state().context);
            if (context == nullptr)
                return false;
            auto const& exception = *trap->state().exception;
            if (outTag != nullptr)
                *outTag = exception.tag;
            if (outPayloadCount != nullptr)
                *outPayloadCount = exception.payload.size();
            auto const count = std::min(payloadCapacity, exception.payload.size());
            auto const written = std::span { payload, count };
            auto converted = std::vector<isoline_val_t> {};
            converted.reserve(count);
            try
            {
                for (auto const& value: exception.payload | std::views::take(count))
                {
                    auto const type = detail::typeOfValue(value);
                    auto cValue = detail::toCValue<isoline_val_t>(*context, value, type);
                    if (cValue)
                        converted.push_back(*cValue);
                    else
                    {
                        // A value the store no longer resolves (a root it refused) is a null of its kind.
                        isoline_error_delete(cValue.error());
                        auto& null = converted.emplace_back();
                        null.kind = detail::toCKind(type);
                    }
                }
            }
            catch (...)
            {
                // Out of memory midway: the references converted so far are the library's to delete, and
                // the caller's array is untouched.
                for (auto& value: converted)
                    isoline_val_delete(&value);
                throw;
            }
            std::ranges::copy(converted, written.begin());
            return true;
        },
        [] { return false; });
}

bool ISOLINE_CALL isoline_error_trap(isoline_error_t const* error, wasm_trap_t const** outTrap) noexcept
{
    auto const* const trap =
        error == nullptr ? nullptr : std::get_if<std::shared_ptr<wasm_trap_t const>>(&error->extra);
    if (trap == nullptr || outTrap == nullptr)
        return false;
    *outTrap = trap->get();
    return true;
}

bool ISOLINE_CALL isoline_error_refusal(isoline_error_t const* error, isoline_refusal_t* outRefusal) noexcept
{
    auto const* const refusal =
        error == nullptr ? nullptr : std::get_if<isoline::runtime::Refusal>(&error->extra);
    if (refusal == nullptr || outRefusal == nullptr)
        return false;
    *outRefusal = toCRefusal(*refusal);
    return true;
}
