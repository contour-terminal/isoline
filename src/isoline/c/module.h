/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Modules: loaded and validated by an engine, described, and shared between stores and threads.
 *
 * A module is loaded by an engine and may be instantiated in any store of an engine of the same identity
 * (the engine, mode, proposals and, for the compiled engine, its target): wasm_module_obtain() into a store
 * of another identity gives NULL, isoline_module_obtain() ISOLINE_ERROR_ENGINE_MISMATCH. A module is
 * immutable and may be read from any thread; its host info belongs to each wasm_module_t object (a copy has
 * its own) and is not synchronised.
 */
#pragma once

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

    /**
     * Loads a module: checks its size against the engine's module byte limit before a byte of it is read,
     * then decodes and validates it and, for the interpreter and the compiled engine, lowers or compiles it.
     * @param engine The engine.
     * @param bytes The module's bytes; NULL only with @p size 0. Not referenced after the call.
     * @param outModule Receives the module, owned by the caller.
     * @return NULL; or MODULE_TOO_LARGE, DECODE, VALIDATION (isoline_error_feature() naming a proposal that
     *         would admit it), COMPILE_LIMIT_EXCEEDED, COMPILE_REFUSED, ENGINE_UNAVAILABLE, INVALID_ARGUMENT.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_module_new(wasm_engine_t* engine,
                                                                 uint8_t const* bytes,
                                                                 size_t size,
                                                                 wasm_module_t** outModule) ISOLINE_NOEXCEPT;

    /**
     * Checks a module as isoline_module_new() loads one, and keeps nothing of it.
     * @return NULL when it would load; else why not, as isoline_module_new().
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_module_validate(wasm_engine_t* engine,
                                                                      uint8_t const* bytes,
                                                                      size_t size) ISOLINE_NOEXCEPT;

    /**
     * A module of @p shared for @p store.
     * @param outModule Receives it, owned by the caller.
     * @return NULL; ENGINE_MISMATCH when @p store's engine is of another identity than the module's;
     *         STORE_DELETED; INVALID_ARGUMENT for a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_module_obtain(
        wasm_store_t* store, wasm_shared_module_t const* shared, wasm_module_t** outModule) ISOLINE_NOEXCEPT;

#if defined(__cplusplus)
}
#endif
