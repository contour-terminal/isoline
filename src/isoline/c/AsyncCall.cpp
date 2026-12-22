// SPDX-License-Identifier: Apache-2.0
//
// async.h: a component store's own loop driven from C (one turn, or until a call resolves within a timeout),
// its wake callback, and the calls an embedder starts without waiting for them, over
// ComponentStore::callAsync()'s PendingCall.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/ComponentStoreContext.hpp>
#include <isoline/c/detail/ComponentValues.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/ReentrancyRows.hpp>
#include <isoline/c/isoline.h>
#include <isoline/meta/EnumRows.hpp>

namespace componentApi = isoline::component::api;
namespace detail = isoline::c::detail;

namespace isoline::c::detail
{
namespace
{

    /// One turn's result and its C constant.
    struct TickRow
    {
        componentApi::TickResult result; ///< The result; equal to the row's index.
        isoline_tick_result_t cResult;   ///< Its C constant.
    };

    /// Every TickResult, in enumerator order.
    constexpr auto TickRows = std::to_array<TickRow>({
        { componentApi::TickResult::Idle, ISOLINE_TICK_IDLE },
        { componentApi::TickResult::Ran, ISOLINE_TICK_RAN },
        { componentApi::TickResult::AwaitingHost, ISOLINE_TICK_AWAITING_HOST },
    });
    static_assert(isoline::meta::rowsAtEnumeratorIndex<componentApi::TickResult::AwaitingHost>(
                      TickRows, &TickRow::result),
                  "TickRows: one row per TickResult, at its enumerator's index");

    /// How a run ended, and its C constant.
    struct RunOutcomeRow
    {
        componentApi::RunOutcome outcome; ///< The outcome; equal to the row's index.
        isoline_run_outcome_t cOutcome;   ///< Its C constant.
    };

    /// Every RunOutcome, in enumerator order.
    constexpr auto RunOutcomeRows = std::to_array<RunOutcomeRow>({
        { componentApi::RunOutcome::Idle, ISOLINE_RUN_IDLE },
        { componentApi::RunOutcome::Done, ISOLINE_RUN_DONE },
        { componentApi::RunOutcome::TimedOut, ISOLINE_RUN_TIMED_OUT },
    });
    static_assert(isoline::meta::rowsAtEnumeratorIndex<componentApi::RunOutcome::TimedOut>(
                      RunOutcomeRows, &RunOutcomeRow::outcome),
                  "RunOutcomeRows: one row per RunOutcome, at its enumerator's index");

    /// Where a call stands, and its C constant.
    struct CallStateRow
    {
        componentApi::PendingState state; ///< The state; equal to the row's index.
        isoline_call_state_t cState;      ///< Its C constant.
    };

    /// Every PendingState, in enumerator order.
    constexpr auto CallStateRows = std::to_array<CallStateRow>({
        { componentApi::PendingState::Running, ISOLINE_CALL_RUNNING },
        { componentApi::PendingState::Returned, ISOLINE_CALL_RETURNED },
        { componentApi::PendingState::Cancelled, ISOLINE_CALL_CANCELLED },
        { componentApi::PendingState::Failed, ISOLINE_CALL_FAILED },
    });
    static_assert(isoline::meta::rowsAtEnumeratorIndex<componentApi::PendingState::Failed>(
                      CallStateRows, &CallStateRow::state),
                  "CallStateRows: one row per PendingState, at its enumerator's index");

} // namespace
} // namespace isoline::c::detail

namespace
{

/// An INVALID_ARGUMENT error saying @p message.
auto invalid(std::string_view message) noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, message);
}

/// A STORE_DELETED error.
auto storeDeleted() noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_STORE_DELETED, 0, "the component store is deleted");
}

/// The REENTRANT_CALL error of running a store's loop from inside it.
auto loopReentered() noexcept -> isoline_error_t*
{
    return detail::newError(
        ISOLINE_ERROR_REENTRANT_CALL, 0, "a component store's loop runs only outside its calls");
}

/// The immortal out-of-memory error.
auto outOfMemory() noexcept -> isoline_error_t*
{
    return detail::hostMemoryExhaustedError();
}

/// @p timeout, which a std::chrono::nanoseconds holds: past its range, its largest.
auto durationOf(uint64_t timeout) noexcept -> std::chrono::nanoseconds
{
    using Count = std::chrono::nanoseconds::rep;
    return std::chrono::nanoseconds { static_cast<Count>(
        std::min<uint64_t>(timeout, static_cast<uint64_t>(std::numeric_limits<Count>::max()))) };
}

/// Runs @p body as the outermost entry into @p context's store, the thread prepared for its engine: a host
/// function it runs that deletes the store defers the store's end until it returns.
template <typename Body>
auto enterLoop(detail::ComponentStoreContext& context, Body const& body) -> isoline_error_t*
{
    if (detail::reentryOutcome(detail::Reentry::ComponentLoop) == detail::ReentryOutcome::Refused
        && context.isRunning())
        return loopReentered();
    if (context.isDrivenElsewhere())
        return detail::drivenElsewhereError();
    auto const thread = context.engine().engine.prepareThread();
    if (!thread)
        return detail::makeError(thread.error());
    auto const scope = detail::ComponentStoreContext::EntryScope { context };
    return body();
}

} // namespace

isoline_error_t* ISOLINE_CALL
isoline_component_store_options_set_wake_callback(isoline_component_store_options_t* options,
                                                  isoline_store_wake_callback_t wake,
                                                  void* context,
                                                  void(ISOLINE_CALL* finalizer)(void*)) noexcept
{
    // Finalizes the context unless the options take it.
    auto finalize = detail::Finalizer { finalizer, context };
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (options == nullptr)
                return invalid("isoline_component_store_options_set_wake_callback: the options are NULL");
            auto waker =
                wake == nullptr
                    ? nullptr
                    : std::make_shared<detail::CallbackStoreWaker>(wake, context, std::move(finalize));
            // The replaced callback is finalized once no store holds it, after the options hold the new one.
            std::swap(options->waker, waker);
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_component_store_tick(isoline_component_store_t* store,
                                                           isoline_tick_result_t* outResult) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (store == nullptr || outResult == nullptr)
                return invalid("isoline_component_store_tick: an argument is NULL");
            // Held for the whole turn: a host function that deletes the store defers its end.
            auto const context = detail::lockContext(store->context);
            if (!context)
                return storeDeleted();
            return enterLoop(*context, [&]() -> isoline_error_t* {
                auto const result = context->store().tick();
                if (!result)
                    return detail::endOfCall(*context, result.error(), nullptr);
                *outResult = detail::TickRows[static_cast<std::size_t>(*result)].cResult;
                return nullptr;
            });
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_component_store_run_until(isoline_component_store_t* store,
                                                                isoline_call_t const* call,
                                                                uint64_t timeoutNanoseconds,
                                                                isoline_run_outcome_t* outOutcome) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (store == nullptr || call == nullptr || outOutcome == nullptr)
                return invalid("isoline_component_store_run_until: an argument is NULL");
            auto const context = detail::lockContext(store->context);
            if (!context)
                return storeDeleted();
            if (context->wasiHost() != nullptr)
                return detail::newError(
                    ISOLINE_ERROR_WASI_SETUP,
                    0,
                    "a WASI store runs on its host's loop: isoline_wasi_host_run_until()");
            return enterLoop(*context, [&]() -> isoline_error_t* {
                auto const outcome = context->store().runUntil(call->pending, durationOf(timeoutNanoseconds));
                if (!outcome)
                    return detail::endOfCall(*context, outcome.error(), nullptr);
                *outOutcome = detail::RunOutcomeRows[static_cast<std::size_t>(*outcome)].cOutcome;
                return nullptr;
            });
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_component_func_call_async(isoline_component_func_t const* func,
                                                                isoline_component_values_t const* arguments,
                                                                isoline_call_t** outCall,
                                                                wasm_trap_t** outTrap) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (func == nullptr || outCall == nullptr)
                return invalid("isoline_component_func_call_async: an argument is NULL");
            *outCall = nullptr;
            if (outTrap != nullptr)
                *outTrap = nullptr;
            auto const context = detail::lockContext(func->context);
            if (!context)
                return storeDeleted();
            if (arguments == nullptr)
                return invalid("isoline_component_func_call_async: the arguments are NULL");
            if (arguments->owner != func->owner)
                return detail::newError(
                    ISOLINE_ERROR_VALUE_TYPE_MISMATCH, 0, "the arguments were built for another function");
            // The callee runs as far as it can at once: as a call does, it may run guest code.
            if (context->isDrivenElsewhere())
                return detail::drivenElsewhereError();
            auto const thread = context->engine().engine.prepareThread();
            if (!thread)
                return detail::makeError(thread.error());
            auto const scope = detail::ComponentStoreContext::EntryScope { *context };
            auto pending = context->store().callAsync(func->function, arguments->values());
            if (!pending)
                return detail::endOfCall(*context, pending.error(), outTrap);
            *outCall = std::make_unique<isoline_call_t>(
                           isoline_call_t { .context = context, .pending = *std::move(pending) })
                           .release();
            return nullptr;
        },
        outOfMemory);
}

isoline_call_state_t ISOLINE_CALL isoline_call_state(isoline_call_t const* call) noexcept
{
    if (call == nullptr || !detail::lockContext(call->context))
        return ISOLINE_CALL_FAILED;
    return detail::CallStateRows[static_cast<std::size_t>(call->pending.state())].cState;
}

isoline_error_t* ISOLINE_CALL isoline_call_take_results(isoline_call_t* call,
                                                        isoline_component_values_t** outResults,
                                                        wasm_trap_t** outTrap) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (call == nullptr || outResults == nullptr)
                return invalid("isoline_call_take_results: an argument is NULL");
            *outResults = nullptr;
            if (outTrap != nullptr)
                *outTrap = nullptr;
            auto const context = detail::lockContext(call->context);
            if (!context)
                return storeDeleted();
            auto results = call->pending.takeResults();
            if (!results)
                return detail::endOfCall(*context, results.error(), outTrap);
            auto values = detail::newValues(*std::move(results), detail::NoValuesOwner);
            values->store = context;
            *outResults = values.release();
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_call_cancel(isoline_call_t* call) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (call == nullptr)
                return invalid("isoline_call_cancel: the call is NULL");
            auto const context = detail::lockContext(call->context);
            if (!context)
                return storeDeleted();
            // The request runs the callee's cancellation now: a host's on-cancel callback, or guest code.
            if (context->isDrivenElsewhere())
                return detail::drivenElsewhereError();
            auto const thread = context->engine().engine.prepareThread();
            if (!thread)
                return detail::makeError(thread.error());
            auto const scope = detail::ComponentStoreContext::EntryScope { *context };
            if (auto cancelled = call->pending.cancel(); !cancelled)
                return detail::endOfCall(*context, cancelled.error(), nullptr);
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_call_delete(isoline_call_t* call) noexcept
{
    delete call;
}
