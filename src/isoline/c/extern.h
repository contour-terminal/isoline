/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Globals, tables and memories beyond what wasm.h can say: values of every kind (v128 included), growth and
 * sizes past 32 bits, and every refusal with its reason.
 *
 * wasm.h's functions over them work with no instance (a host's own global, table or memory, or an instance's
 * export alike) and refuse quietly: wasm_global_set() of a const global or a value not of its type has no
 * effect, wasm_table_set() and wasm_table_grow() past what the table takes return false, wasm_memory_new()
 * past the store's limit returns NULL. wasm_global_get() of a value wasm_val_t cannot hold (a v128), or of a
 * deleted store's global, gives a value of kind ISOLINE_VALKIND_INVALID. wasm_memory_data() is valid until
 * the memory next grows or the store is next called into; a shared memory has no such bytes (NULL).
 */
#pragma once

#include <stdint.h>

#include <isoline/c/error.h>
#include <isoline/c/export.h>
#include <isoline/c/val.h>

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

    /**
     * The size of @p memory, in pages of its own page size, exactly (wasm_memory_size() clamps to 32 bits).
     * @return NULL; STORE_DELETED; INVALID_ARGUMENT for NULL.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_memory_size_pages(wasm_memory_t const* memory,
                                                                        uint64_t* outPages) ISOLINE_NOEXCEPT;

    /**
     * Grows @p table by @p delta elements holding @p init (NULL: the null of its element type).
     * @param outPreviousSize Receives its size before; NULL when not wanted.
     * @return NULL; GROWTH_REFUSED with isoline_error_refusal() the reason; VALUE_MISMATCH for an @p init not
     * of its element type or of another store; STORE_DELETED; INVALID_ARGUMENT for NULL.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_table_grow(wasm_table_t* table,
                                                                 uint64_t delta,
                                                                 wasm_ref_t* init,
                                                                 uint64_t* outPreviousSize) ISOLINE_NOEXCEPT;

    /**
     * The size of @p table, in elements, exactly (wasm_table_size() clamps to 32 bits).
     * @return NULL; STORE_DELETED; INVALID_ARGUMENT for NULL.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_table_size(wasm_table_t const* table,
                                                                 uint64_t* outSize) ISOLINE_NOEXCEPT;

    /**
     * Makes a global of @p store, of @p type, holding @p value: of any kind, which wasm_global_new() cannot
     * (a v128).
     * @param outGlobal Receives it, owned by the caller; untouched on an error.
     * @return NULL; VALUE_MISMATCH for a value not of the type or of another store; INVALID_ARGUMENT for
     * NULL, a nonzero reserved byte or a type naming a concrete heap; REENTRANT_CALL while the store runs a
     *         call; STORE_DELETED.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_global_new(wasm_store_t* store,
                                                                 wasm_globaltype_t const* type,
                                                                 isoline_val_t const* value,
                                                                 wasm_global_t** outGlobal) ISOLINE_NOEXCEPT;

    /**
     * The value of @p global, of any kind.
     * @param outValue Receives it; a reference it holds is the caller's (isoline_val_delete()).
     * @return NULL; LIMIT_EXCEEDED for a GC object past ISOLINE_LIMIT_HOST_ROOTS; STORE_DELETED;
     *         INVALID_ARGUMENT for NULL.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_global_get(wasm_global_t const* global,
                                                                 isoline_val_t* outValue) ISOLINE_NOEXCEPT;

    /**
     * Assigns @p value to @p global.
     * @return NULL; IMMUTABLE_GLOBAL for a const global; VALUE_MISMATCH for a value not of its type or of
     * another store; INVALID_ARGUMENT for NULL or a nonzero reserved byte; STORE_DELETED.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_global_set(wasm_global_t* global,
                                                                 isoline_val_t const* value) ISOLINE_NOEXCEPT;

#if defined(__cplusplus)
}
#endif
