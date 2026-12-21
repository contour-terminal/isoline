/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Instances, beyond what wasm.h can say: why an instantiation was refused, and the tags a module exports.
 *
 * Imports are bound by position, one extern per import in import order, as wasm.h's wasm_instance_new() binds
 * them: names play no part, so two imports of one name bind two externs. Every extern must be of the store
 * the module is instantiated in.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <isoline/c/error.h>
#include <isoline/c/export.h>

/* After export.h, which gives wasm.h's WASM_API_EXTERN the C API's annotation. */
#include <wasm.h>

#if defined(__cplusplus)
extern "C"
{
#endif

    /** An exception tag of a store: an extern of kind WASM_EXTERN_TAG, which wasm.h has no type of. */
    typedef struct isoline_tag_t isoline_tag_t;

    /**
     * The tag @p value is, the same object; NULL when it is no tag, and for NULL. Like wasm.h's
     * wasm_extern_as_func(), it gives no new object: deleting @p value deletes it.
     */
    ISOLINE_API isoline_tag_t* ISOLINE_CALL isoline_extern_as_tag(wasm_extern_t* value) ISOLINE_NOEXCEPT;

    /** The extern @p tag is, the same object; NULL for NULL. */
    ISOLINE_API wasm_extern_t* ISOLINE_CALL isoline_tag_as_extern(isoline_tag_t* tag) ISOLINE_NOEXCEPT;

    /**
     * The type of @p tag, owned by the caller; NULL for NULL, for a tag whose store is deleted, and when the
     * host has no memory for it.
     */
    ISOLINE_API wasm_tagtype_t* ISOLINE_CALL isoline_tag_type(isoline_tag_t const* tag) ISOLINE_NOEXCEPT;

    /** Deletes @p tag; NULL is nothing to do. */
    ISOLINE_API void ISOLINE_CALL isoline_tag_delete(isoline_tag_t* tag) ISOLINE_NOEXCEPT;

    /**
     * The import @p error is reported at, by its index in the module's import section: for UNKNOWN_IMPORT,
     * INCOMPATIBLE_IMPORT and a FOREIGN_STORE of an import.
     * @return Whether it names one; @p outIndex is written only then.
     */
    ISOLINE_API bool ISOLINE_CALL isoline_error_import_index(isoline_error_t const* error,
                                                             uint32_t* outIndex) ISOLINE_NOEXCEPT;

    /**
     * Instantiates @p module in @p store, its imports bound by position.
     * @param imports One extern per import of @p module, in import order, each of @p store; NULL with
     *        @p importCount 0 for none. A NULL extern is an import with nothing given for it
     * (UNKNOWN_IMPORT).
     * @param outInstance Receives the instance, owned by the caller, when it was made.
     * @param outTrap Receives the trap initializing the instance ended with (a segment out of bounds, a start
     *        function that trapped or was interrupted), owned by the caller; NULL when it did not. When NULL,
     * such a failure is reported as an error of code CALL instead.
     * @return NULL when nothing refused the instance (it may have trapped while initializing, @p outTrap
     * says); else ENGINE_MISMATCH, IMPORT_COUNT_MISMATCH, UNKNOWN_IMPORT or INCOMPATIBLE_IMPORT or
     * FOREIGN_STORE (isoline_error_import_index() naming the import), LIMIT_EXCEEDED (isoline_error_limit()
     * naming the limit), ALLOCATION_FAILURE, STORE_DELETED, INVALID_ARGUMENT.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_instance_new(wasm_store_t* store,
                                                                   wasm_module_t const* module,
                                                                   wasm_extern_t const* const* imports,
                                                                   size_t importCount,
                                                                   wasm_instance_t** outInstance,
                                                                   wasm_trap_t** outTrap) ISOLINE_NOEXCEPT;

#if defined(__cplusplus)
}
#endif
