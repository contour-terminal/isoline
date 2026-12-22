/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A component store's own loop, and the calls an embedder starts without waiting for them.
 *
 * Every component store runs its own loop: isoline_component_func_call_async() starts a call and returns
 * before it resolves; isoline_component_store_tick() runs one turn of the loop and never waits;
 * isoline_component_store_run_until() runs it until a call resolves or a timeout passes, parking on the
 * store's waiter while it awaits the host (an interrupt ends that park). An embedder's event loop learns that
 * a store has work through the store's wake callback (isoline_component_store_options_set_wake_callback()),
 * which a completion from any thread calls: it then ticks the store, or runs it until, on the store's thread,
 * and reads isoline_call_state(). Isoline makes no thread for it.
 *
 * Every callback the loop runs (a host function, a resource's destroy callback) runs on the thread driving
 * the store, inside tick, run_until, a synchronous call, or a host call one of them made. The wake callback
 * is the exception: any thread, and never from the interrupt.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <isoline/c/component.h>
#include <isoline/c/component_value.h>
#include <isoline/c/error.h>
#include <isoline/c/export.h>

/* After export.h, which gives wasm.h's WASM_API_EXTERN the C API's annotation. */
#include <wasm.h>

/**
 * Tells an embedder that a store's loop has something new to look at: a host completion arrived, a stream
 * woke, a call's record was released. A hint: it may come spuriously, several times for one turn, on any
 * thread, the store's own included. It must not block, nor call into Isoline; an asyncio binding calls
 * loop.call_soon_threadsafe(tick) from it, an epoll loop writes an eventfd it made itself. The interrupt
 * never calls it.
 */
typedef void(ISOLINE_CALL* isoline_store_wake_callback_t)(void* context);

/** What one turn of a store's loop did: one of the ISOLINE_TICK_ constants. */
typedef uint8_t isoline_tick_result_t;

/** What isoline_component_store_tick() reports. */
enum isoline_tick_result_enum
{
    ISOLINE_TICK_IDLE,          /**< Nothing was ready, and nothing the host owes can make anything so. */
    ISOLINE_TICK_RAN,           /**< It resumed a guest thread. */
    ISOLINE_TICK_AWAITING_HOST, /**< Nothing was ready; a host completion outstanding may make something so.
                                 */
};

/** How isoline_component_store_run_until() ended: one of the ISOLINE_RUN_ constants. */
typedef uint8_t isoline_run_outcome_t;

/** What isoline_component_store_run_until() reports. */
enum isoline_run_outcome_enum
{
    ISOLINE_RUN_IDLE,      /**< The call has not resolved, and nothing can change without the host. */
    ISOLINE_RUN_DONE,      /**< The call resolved: it returned, or it was cancelled. */
    ISOLINE_RUN_TIMED_OUT, /**< The timeout passed while it awaited the host: the call runs on, the store
                              live. */
};

/** Where a call stands: one of the ISOLINE_CALL_ state constants. */
typedef uint8_t isoline_call_state_t;

/** What isoline_call_state() reports. */
enum isoline_call_state_enum
{
    ISOLINE_CALL_RUNNING,   /**< It has not resolved: the store's loop runs it on. */
    ISOLINE_CALL_RETURNED,  /**< It returned: its results are there to take. */
    ISOLINE_CALL_CANCELLED, /**< It resolved cancelled, as its caller asked. */
    ISOLINE_CALL_FAILED,    /**< It never will: its store locked down, or is gone. */
};

/**
 * A call started by isoline_component_func_call_async() and not let go of, owned by its receiver. It refers
 * to its store weakly: once the store is gone it is FAILED, and taking or cancelling it is refused
 * (STORE_DELETED). It has no completion callback: after a wake the embedder ticks or runs the store and reads
 * its state.
 */
typedef struct isoline_call_t isoline_call_t;

#if defined(__cplusplus)
extern "C"
{
#endif

    /**
     * Gives the stores made with @p options a wake callback, replacing the one they had (whose finalizer then
     * runs, unless a store still holds it).
     * @param wake The callback; NULL for none.
     * @param finalizer Called once with @p context after the last wake that can come: when the options, and
     * every store made with them, are gone. NULL for none. Called also when the callback is refused.
     * @return NULL; or INVALID_ARGUMENT for NULL options.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_store_options_set_wake_callback(isoline_component_store_options_t* options,
                                                      isoline_store_wake_callback_t wake,
                                                      void* context,
                                                      void(ISOLINE_CALL* finalizer)(void*)) ISOLINE_NOEXCEPT;

    /**
     * Runs one turn of @p store's loop: the host's completions posted so far, then one ready guest thread. It
     * never waits.
     * @param outResult Receives what the turn did.
     * @return NULL; REENTRANT_CALL from inside the store (a host function); STORE_DELETED; INVALID_ARGUMENT
     * for a NULL argument; or CALL, holding the trap of a failure that locked the store down (LOCKED_DOWN
     * once it is).
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_store_tick(
        isoline_component_store_t* store, isoline_tick_result_t* outResult) ISOLINE_NOEXCEPT;

    /**
     * Runs @p store's loop until @p call resolved, waiting for the host while nothing is ready, for at most
     * @p timeoutNanoseconds in all (0: run what is ready, and return). A timeout is an outcome, never an
     * error. An interrupt ends the wait: the call fails INTERRUPTED and the store locks down; no embedder
     * code runs.
     * @param outOutcome Receives how it ended.
     * @return NULL; REENTRANT_CALL from inside the store; FOREIGN_STORE for a call of another store;
     *         STORE_DELETED; INVALID_ARGUMENT for a NULL argument; or CALL, holding the trap of a failure
     * that locked the store down (INTERRUPTED, LOCKED_DOWN, a guest's trap, a host failure).
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_store_run_until(isoline_component_store_t* store,
                                      isoline_call_t const* call,
                                      uint64_t timeoutNanoseconds,
                                      isoline_run_outcome_t* outOutcome) ISOLINE_NOEXCEPT;

    /**
     * Starts a call of @p func with @p arguments, which it lends, and returns before it resolves; the callee
     * runs as far as it can at once. Allowed from inside a host function: the outer loop runs the call on.
     * @param arguments Built by isoline_component_func_arguments() of this function.
     * @param outCall Receives the call, owned by the caller; NULL when it failed.
     * @param outTrap Receives how what ran at once ended abruptly, owned by the caller, else NULL; when NULL,
     * an abrupt end is an error of code CALL holding the trap.
     * @return NULL; VALUE_TYPE_MISMATCH for arguments of another function; VALUE_BUDGET_EXCEEDED when the
     * store has no room for the arguments it keeps; STORE_DELETED; THREAD_PREPARATION_UNAVAILABLE;
     *         INVALID_ARGUMENT for a NULL argument; CALL.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_func_call_async(isoline_component_func_t const* func,
                                      isoline_component_values_t const* arguments,
                                      isoline_call_t** outCall,
                                      wasm_trap_t** outTrap) ISOLINE_NOEXCEPT;

    /** Where @p call stands; ISOLINE_CALL_FAILED for NULL, and once its store is gone. */
    ISOLINE_API isoline_call_state_t ISOLINE_CALL isoline_call_state(isoline_call_t const* call)
        ISOLINE_NOEXCEPT;

    /**
     * Takes @p call's results, once it returned; they are handed over once.
     * @param outResults Receives them, one root per result, owned by the caller; NULL when it did not return.
     * @param outTrap Receives why it did not return, owned by the caller (CANCELLED, LOCKED_DOWN), else NULL;
     *        when NULL, that end is an error of code CALL holding the trap.
     * @return NULL; INVALID_ARGUMENT while it runs, once they were taken, or for a NULL argument;
     * STORE_DELETED; CALL.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_call_take_results(isoline_call_t* call,
                              isoline_component_values_t** outResults,
                              wasm_trap_t** outTrap) ISOLINE_NOEXCEPT;

    /**
     * Asks for @p call's cancellation, on its store's thread (from another thread an embedder interrupts the
     * store, or marshals the cancel to it). A callee that has not started is cancelled at once; a started one
     * learns of it and resolves cancelled, or returns anyway, now or in a later turn. Nothing for a call that
     * resolved.
     * @return NULL; STORE_DELETED; INVALID_ARGUMENT for NULL; or CALL, holding the trap of a failure what the
     *         request ran locked the store down with.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_call_cancel(isoline_call_t* call) ISOLINE_NOEXCEPT;

    /**
     * Lets go of @p call, on its store's thread: it runs on, and nobody takes what it resolves with. NULL is
     * nothing to do.
     */
    ISOLINE_API void ISOLINE_CALL isoline_call_delete(isoline_call_t* call) ISOLINE_NOEXCEPT;

#if defined(__cplusplus)
}
#endif
