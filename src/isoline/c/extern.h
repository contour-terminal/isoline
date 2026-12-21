/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Globals, tables and memories beyond what wasm.h can say: growth that reports why it was refused.
 */
#pragma once

#include <stdint.h>

#include <isoline/c/error.h>
#include <isoline/c/export.h>

/* After export.h, which gives wasm.h's WASM_API_EXTERN the C API's annotation. */
#include <wasm.h>

#if defined(__cplusplus)
extern "C"
{
#endif

    /**
     * Grows @p memory by @p deltaPages pages of its own page size.
     * @param outPreviousPages Receives its size before, in pages; NULL when not wanted.
     * @return NULL; GROWTH_REFUSED, its detail and isoline_error_refusal() the reason (past the type's
     * maximum, the store's limit, the host's memory); STORE_DELETED for a memory of a deleted store;
     *         INVALID_ARGUMENT for NULL.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_memory_grow(
        wasm_memory_t* memory, uint64_t deltaPages, uint64_t* outPreviousPages) ISOLINE_NOEXCEPT;

#if defined(__cplusplus)
}
#endif
