/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Stores: their own limits, what they hold of them, and their interrupt.
 *
 * A store keeps to its engine's limits (isoline_engine_options_set_limit()) unless its own options override
 * them, key by key: a key an isoline_store_options_t leaves unset is the engine's. wasm_store_new() is a
 * store of the engine's limits, its nestings fitted to the creating thread's stack
 * (ISOLINE_STACK_FIT_THREAD).
 *
 * A store ends at wasm_store_delete(), whatever still refers into it: a function, memory or instance of a
 * deleted store refuses every later use (NULL, false, 0, or ISOLINE_ERROR_STORE_DELETED), and is deleted
 * as usual. Finalizers given with host info run then, once each. Only a handle used after its own _delete,
 * and a borrowed pointer used past its window, remain undefined.
 *
 * A store and everything that refers into it are used by one thread at a time, and may move between threads.
 * The one call allowed from another thread while the store runs is isoline_interrupt_handle_interrupt().
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <isoline/c/engine.h>
#include <isoline/c/error.h>
#include <isoline/c/export.h>

/* After export.h, which gives wasm.h's WASM_API_EXTERN the C API's annotation. */
#include <wasm.h>

#if defined(__cplusplus)
extern "C"
{
#endif

    /** A store's options: opaque, set key by key; a key left unset is the engine's. */
    typedef struct isoline_store_options_t isoline_store_options_t;

    /** How a store takes ISOLINE_LIMIT_NESTED_INVOCATIONS against its creating thread's stack: an
     * ISOLINE_STACK_FIT_ constant. */
    typedef uint8_t isoline_stack_fit_t;

    /** How a store's nestings meet the creating thread's stack. */
    enum isoline_stack_fit_enum
    {
        /**
         * The default, and wasm_store_new()'s: the nestings are lowered to as many as the creating thread's
         * stack holds, 64 KiB of it set aside for the embedder's own frames, so a store is made on a thread
         * of any stack that holds one (a macOS thread's 512 KiB, Windows' 1 MiB main thread). Fewer nestings
         * only make a deep Wasm -> host -> Wasm recursion trap sooner; isoline_store_limit() reads how many
         * the store took. Where the thread's bounds are unknown, the limit is kept as given.
         */
        ISOLINE_STACK_FIT_THREAD,
        /** As given: a store whose nestings the creating thread's stack cannot hold is refused
         * (INVALID_ARGUMENT), never lowered. */
        ISOLINE_STACK_FIT_AS_GIVEN,
    };

    /** What interrupts a store's calls, from any thread: it shares the store's interrupter, and may outlive
     * the store. */
    typedef struct isoline_interrupt_handle_t isoline_interrupt_handle_t;

    /**
     * Makes options that set nothing: a store of them keeps to its engine's limits.
     * @param outOptions Receives the options, owned by the caller.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_store_options_new(isoline_store_options_t** outOptions)
        ISOLINE_NOEXCEPT;

    /** Deletes @p options; NULL is nothing to do. */
    ISOLINE_API void ISOLINE_CALL isoline_store_options_delete(isoline_store_options_t* options)
        ISOLINE_NOEXCEPT;

    /**
     * Overrides one limit for the stores made of @p options; it may be raised above the engine's as well as
     * lowered.
     * @return NULL; UNKNOWN_OPTION for a limit the library does not know; INVALID_ARGUMENT for a value past
     * the limit's width.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_store_options_set_limit(
        isoline_store_options_t* options, isoline_limit_t limit, uint64_t value) ISOLINE_NOEXCEPT;

    /**
     * Chooses how the stores made of @p options take their nestings against the creating thread's stack.
     * @param fit An ISOLINE_STACK_FIT_ constant; ISOLINE_STACK_FIT_THREAD unless set.
     * @return NULL; INVALID_ARGUMENT for NULL options or a value no constant has.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_store_options_set_stack_fit(
        isoline_store_options_t* options, isoline_stack_fit_t fit) ISOLINE_NOEXCEPT;

    /**
     * Makes a store for modules of @p engine, under @p options.
     * @param engine The engine; the store keeps it alive.
     * @param options The options, read and not kept; NULL keeps every limit of the engine, fitted to the
     *        calling thread's stack (ISOLINE_STACK_FIT_THREAD), as wasm_store_new() does.
     * @param outStore Receives the store, owned by the caller (wasm_store_delete()).
     * @return NULL; INVALID_ARGUMENT for a NULL engine or out parameter, or for limits that need more native
     *         stack than the calling thread has (ISOLINE_STACK_FIT_AS_GIVEN, or a stack that holds not one
     *         nesting); ENGINE_UNAVAILABLE when the engine cannot run on this thread.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_store_new(wasm_engine_t* engine,
                                                                isoline_store_options_t const* options,
                                                                wasm_store_t** outStore) ISOLINE_NOEXCEPT;

    /**
     * Reads how much of @p limit @p store holds now, in the unit of the limit.
     * @return NULL; UNKNOWN_OPTION for a limit the library does not know; INVALID_ARGUMENT for a NULL
     * argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_store_used(wasm_store_t const* store,
                                                                 isoline_limit_t limit,
                                                                 uint64_t* outUsed) ISOLINE_NOEXCEPT;

    /**
     * Reads one of the limits @p store keeps to: its own where its options set it, else its engine's.
     * @return NULL; UNKNOWN_OPTION for a limit the library does not know; INVALID_ARGUMENT for a NULL
     * argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_store_limit(wasm_store_t const* store,
                                                                  isoline_limit_t limit,
                                                                  uint64_t* outValue) ISOLINE_NOEXCEPT;

    /**
     * A handle to @p store's interrupter, owned by the caller (isoline_interrupt_handle_delete()); NULL for
     * NULL, or when the host has no memory for it.
     */
    ISOLINE_API isoline_interrupt_handle_t* ISOLINE_CALL
    isoline_store_interrupt_handle(wasm_store_t const* store) ISOLINE_NOEXCEPT;

    /**
     * Interrupts the store: the call running in it ends (ISOLINE_CALL_FAILURE_INTERRUPTED) at its next poll,
     * and every later call and instantiation ends so too, for good. Wait-free, lock-free and
     * async-signal-safe, from any thread, also after the store is deleted. NULL is nothing to do.
     */
    ISOLINE_API void ISOLINE_CALL isoline_interrupt_handle_interrupt(isoline_interrupt_handle_t const* handle)
        ISOLINE_NOEXCEPT;

    /** Whether the store was interrupted; false for NULL. */
    ISOLINE_API bool ISOLINE_CALL
    isoline_interrupt_handle_is_interrupted(isoline_interrupt_handle_t const* handle) ISOLINE_NOEXCEPT;

    /** Deletes @p handle; not async-signal-safe. NULL is nothing to do. */
    ISOLINE_API void ISOLINE_CALL isoline_interrupt_handle_delete(isoline_interrupt_handle_t* handle)
        ISOLINE_NOEXCEPT;

#if defined(__cplusplus)
}
#endif
