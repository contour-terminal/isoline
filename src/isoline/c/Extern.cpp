// SPDX-License-Identifier: Apache-2.0
//
// extern.h: globals of every value, growth and sizes past 32 bits, and every refusal with its reason.
#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/c/detail/ExternAccess.hpp>
#include <isoline/c/detail/Externs.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;

isoline_error_t* ISOLINE_CALL isoline_memory_grow(wasm_memory_t* memory,
                                                  uint64_t deltaPages,
                                                  uint64_t* outPreviousPages) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (memory == nullptr)
                return detail::newError(
                    ISOLINE_ERROR_INVALID_ARGUMENT, 0, "isoline_memory_grow: the memory is NULL");
            auto const context = detail::lockContext(memory->context());
            if (context == nullptr)
                return detail::newError(ISOLINE_ERROR_STORE_DELETED, 0, "the memory's store is deleted");
            auto const previous = context->store().growMemory(memory->handle(), deltaPages);
            if (!previous)
                return detail::makeError(previous.error());
            if (outPreviousPages != nullptr)
                *outPreviousPages = *previous;
            return nullptr;
        },
        [] { return detail::hostMemoryExhaustedError(); });
}

namespace
{

/// Writes the value @p outcome gives to @p out, if one is wanted.
/// @return Null, or the error @p outcome holds.
auto reportInto(std::expected<uint64_t, isoline_error_t*> const& outcome, uint64_t* out) noexcept
    -> isoline_error_t*
{
    if (!outcome)
        return outcome.error();
    if (out != nullptr)
        *out = *outcome;
    return nullptr;
}

} // namespace

isoline_error_t* ISOLINE_CALL isoline_memory_size_pages(wasm_memory_t const* memory,
                                                        uint64_t* outPages) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (outPages == nullptr)
                return detail::newError(
                    ISOLINE_ERROR_INVALID_ARGUMENT, 0, "isoline_memory_size_pages: outPages is NULL");
            return reportInto(detail::memoryPages(memory), outPages);
        },
        [] { return detail::hostMemoryExhaustedError(); });
}

isoline_error_t* ISOLINE_CALL isoline_table_grow(wasm_table_t* table,
                                                 uint64_t delta,
                                                 wasm_ref_t* init,
                                                 uint64_t* outPreviousSize) noexcept
{
    return detail::boundary(
        [&] { return reportInto(detail::growTable(table, delta, init), outPreviousSize); },
        [] { return detail::hostMemoryExhaustedError(); });
}

isoline_error_t* ISOLINE_CALL isoline_table_size(wasm_table_t const* table, uint64_t* outSize) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (outSize == nullptr)
                return detail::newError(
                    ISOLINE_ERROR_INVALID_ARGUMENT, 0, "isoline_table_size: outSize is NULL");
            return reportInto(detail::tableSize(table), outSize);
        },
        [] { return detail::hostMemoryExhaustedError(); });
}

isoline_error_t* ISOLINE_CALL isoline_global_new(wasm_store_t* store,
                                                 wasm_globaltype_t const* type,
                                                 isoline_val_t const* value,
                                                 wasm_global_t** outGlobal) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (outGlobal == nullptr)
                return detail::newError(
                    ISOLINE_ERROR_INVALID_ARGUMENT, 0, "isoline_global_new: outGlobal is NULL");
            auto global = detail::newGlobal(store, type, value);
            if (!global)
                return global.error();
            *outGlobal = global->release();
            return nullptr;
        },
        [] { return detail::hostMemoryExhaustedError(); });
}

isoline_error_t* ISOLINE_CALL isoline_global_get(wasm_global_t const* global,
                                                 isoline_val_t* outValue) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (outValue == nullptr)
                return detail::newError(
                    ISOLINE_ERROR_INVALID_ARGUMENT, 0, "isoline_global_get: outValue is NULL");
            return detail::getGlobal(global, *outValue);
        },
        [] { return detail::hostMemoryExhaustedError(); });
}

isoline_error_t* ISOLINE_CALL isoline_global_set(wasm_global_t* global, isoline_val_t const* value) noexcept
{
    return detail::boundary([&] { return detail::setGlobal(global, value); },
                            [] { return detail::hostMemoryExhaustedError(); });
}
