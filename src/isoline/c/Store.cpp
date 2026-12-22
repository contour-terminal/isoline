// SPDX-License-Identifier: Apache-2.0
//
// store.h: stores of keyed limits over their engine's, what they hold, and their interrupt.
#include <memory>
#include <string_view>
#include <utility>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/EngineRows.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;

namespace
{

/// The limits a store of @p engine keeps to under @p options: the engine's, each key @p options set replaced.
[[nodiscard]] auto limitsOf(detail::EngineState const& engine,
                            isoline_store_options_t const* options) noexcept -> detail::LimitValues
{
    auto limits = detail::LimitValues { .store = engine.engine.config().store,
                                        .maxForeignObjects = engine.maxForeignObjects };
    if (options != nullptr)
        for (auto const& [row, value]: std::views::zip(detail::CLimitRows, options->limits))
            if (value)
                row.set(limits, *value);
    return limits;
}

/// An INVALID_ARGUMENT error saying @p message.
auto invalid(std::string_view message) noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, message);
}

/// The UNKNOWN_OPTION error of a limit key no row has.
auto unknownLimit() noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_UNKNOWN_OPTION, 0, "no limit has that number");
}

/// The STORE_DELETED error.
auto storeDeleted() noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_STORE_DELETED, 0, "the store is deleted");
}

/// The immortal out-of-memory error.
auto outOfMemory() noexcept -> isoline_error_t*
{
    return detail::hostMemoryExhaustedError();
}

} // namespace

isoline_error_t* ISOLINE_CALL isoline_store_options_new(isoline_store_options_t** outOptions) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (outOptions == nullptr)
                return invalid("isoline_store_options_new: the out parameter is NULL");
            *outOptions = std::make_unique<isoline_store_options_t>().release();
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_store_options_delete(isoline_store_options_t* options) noexcept
{
    delete options;
}

isoline_error_t* ISOLINE_CALL isoline_store_options_set_limit(isoline_store_options_t* options,
                                                              isoline_limit_t limit,
                                                              uint64_t value) noexcept
{
    if (options == nullptr)
        return invalid("isoline_store_options_set_limit: the options are NULL");
    auto const* const row = detail::limitRow(limit);
    if (row == nullptr)
        return unknownLimit();
    if (value > row->maximum)
        return invalid("the value is past the limit's width");
    options->limits[limit - 1] = value;
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_store_options_set_stack_fit(isoline_store_options_t* options,
                                                                  isoline_stack_fit_t fit) noexcept
{
    if (options == nullptr)
        return invalid("isoline_store_options_set_stack_fit: the options are NULL");
    auto const* const row = detail::findRow(detail::StackFitRows, &detail::StackFitRow::cFit, fit);
    if (row == nullptr)
        return invalid("no stack fit has that number");
    options->stackFit = row->fit;
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_store_new(wasm_engine_t* engine,
                                                isoline_store_options_t const* options,
                                                wasm_store_t** outStore) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (engine == nullptr || outStore == nullptr)
                return invalid("isoline_store_new: an argument is NULL");
            auto context = detail::StoreContext::create(
                engine->state,
                limitsOf(*engine->state, options),
                options == nullptr ? isoline::api::StackFit::FitToThisThread : options->stackFit);
            if (!context)
                return context.error();
            *outStore = std::make_unique<wasm_store_t>(std::move(*context)).release();
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_store_used(wasm_store_t const* store,
                                                 isoline_limit_t limit,
                                                 uint64_t* outUsed) noexcept
{
    if (store == nullptr || outUsed == nullptr)
        return invalid("isoline_store_used: an argument is NULL");
    auto const* const row = detail::limitRow(limit);
    if (row == nullptr)
        return unknownLimit();
    if (store->context->isDeleted())
        return storeDeleted();
    // The C layer's one limit of its own counts the foreign objects it made.
    *outUsed = row->limit ? store->context->store().used(*row->limit) : store->context->foreignCount();
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_store_limit(wasm_store_t const* store,
                                                  isoline_limit_t limit,
                                                  uint64_t* outValue) noexcept
{
    if (store == nullptr || outValue == nullptr)
        return invalid("isoline_store_limit: an argument is NULL");
    auto const* const row = detail::limitRow(limit);
    if (row == nullptr)
        return unknownLimit();
    // The C++ store's limits, as Store::create() settled them, and the C layer's own.
    *outValue =
        row->get(detail::LimitValues { .store = store->context->store().limits(),
                                       .maxForeignObjects = store->context->limits().maxForeignObjects });
    return nullptr;
}

isoline_interrupt_handle_t* ISOLINE_CALL isoline_store_interrupt_handle(wasm_store_t const* store) noexcept
{
    return detail::boundary(
        [&]() -> isoline_interrupt_handle_t* {
            if (store == nullptr)
                return nullptr;
            auto const& interrupter = store->context->store().interrupter();
            return std::make_unique<isoline_interrupt_handle_t>(interrupter, interrupter.get()).release();
        },
        [] { return static_cast<isoline_interrupt_handle_t*>(nullptr); });
}

void ISOLINE_CALL isoline_interrupt_handle_interrupt(isoline_interrupt_handle_t const* handle) noexcept
{
    // Through the raw pointer alone: wait-free and async-signal-safe, as Interrupter::interrupt() is.
    if (handle != nullptr)
        handle->interrupter->interrupt();
}

bool ISOLINE_CALL isoline_interrupt_handle_is_interrupted(isoline_interrupt_handle_t const* handle) noexcept
{
    return handle != nullptr && handle->interrupter->state() == isoline::api::InterruptState::Interrupted;
}

void ISOLINE_CALL isoline_interrupt_handle_delete(isoline_interrupt_handle_t* handle) noexcept
{
    delete handle;
}
