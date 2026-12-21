// SPDX-License-Identifier: Apache-2.0
//
// extern.h: growth of a store's memories that reports why it was refused.
#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/ErrorRows.hpp>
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
