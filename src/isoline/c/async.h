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
 * An asynchronous host function (isoline_component_interface_bind_async_func()) receives a counted completion
 * (isoline_host_completion_t) that any thread may settle; what it returns is built on the store's thread.
 *
 * Every callback the loop runs (a host function, a result producer, a cancel callback, a resource's destroy
 * callback) runs on the thread driving the store, inside tick, run_until, a synchronous call, or a host call
 * one of them made. The wake callback is the exception: any thread, and never from the interrupt.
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

/**
 * The host's end of one call of an asynchronous host function
 * (isoline_component_interface_bind_async_func()), reference-counted: the start callback receives one
 * reference, isoline_host_completion_copy() adds one, and isoline_host_completion_release() lets one go, each
 * on any thread. Exactly one of _resolve(), _fail() and _cancelled() settles the call, once, from any thread,
 * during the start callback or later. The last release with the call unsettled abandons it: it never
 * resolves, and no longer counts as outstanding, so a guest only it could wake deadlocks rather than waits
 * for ever. Once the call's store is gone, every settlement does nothing.
 */
typedef struct isoline_host_completion_t isoline_host_completion_t;

/**
 * An asynchronous host function's start: reads @p arguments (one root per parameter, lent for the callback)
 * and settles @p completion now or later, from any thread. It runs on the thread driving the store, and may
 * call into the store as a host function may, and start calls of its own, but not run the store's loop.
 * @param completion One reference, the callee's to release.
 */
typedef void(ISOLINE_CALL* isoline_component_async_func_callback_t)(
    void* context,
    isoline_component_caller_t* caller,
    isoline_component_values_t const* arguments,
    isoline_host_completion_t* completion);

/**
 * Builds an asynchronous host call's results into @p results (one root per result, lent: never finished by
 * the producer). It runs on the thread driving the store, once; or never, when the call ended first.
 * @return NULL for success; else an error, which the library takes: the call ends with a HOST_FAILURE trap
 * carrying its message, and the store locks down.
 */
typedef isoline_error_t*(ISOLINE_CALL* isoline_result_producer_t)(void* context,
                                                                  isoline_component_value_builder_t* results);

/** What a stream's producer or consumer answers a guest's copy: one of the ISOLINE_STREAM_ progress
 * constants. */
typedef uint8_t isoline_stream_progress_t;

/** What isoline_stream_produce_callback_t and isoline_stream_consume_callback_t answer. */
enum isoline_stream_progress_enum
{
    ISOLINE_STREAM_PENDING,   /**< Not now: it keeps a copy of the waker, and wakes it when it can go on. */
    ISOLINE_STREAM_COMPLETED, /**< It moved what it could; it must have moved something when asked to. */
    ISOLINE_STREAM_DROPPED,   /**< It moved what it could, and its side is done: the stream ends. */
    ISOLINE_STREAM_CANCELLED, /**< It finished early a copy it was asked to finish (ISOLINE_STREAM_FINISH). */
};

/** Whether a producer or consumer is asked to finish a copy now: one of the ISOLINE_STREAM_ finish constants.
 */
typedef uint8_t isoline_stream_finish_t;

/** What a stream callback is asked. */
enum isoline_stream_finish_enum
{
    ISOLINE_STREAM_GO_ON,  /**< Move what it can, or answer PENDING. */
    ISOLINE_STREAM_FINISH, /**< The guest cancels the copy: finish now (CANCELLED, or what it moved). */
};

/** A guest's pending read of a byte stream, which a producer writes into: valid only inside its callback. */
typedef struct isoline_stream_destination_t isoline_stream_destination_t;

/** A guest's pending write to a byte stream, which a consumer reads out of: valid only inside its callback.
 */
typedef struct isoline_stream_source_t isoline_stream_source_t;

/**
 * What has the store ask a producer or consumer that answered PENDING again: lent to its callback, kept with
 * isoline_stream_waker_copy(), woken from any thread, after the store too (where it does nothing).
 */
typedef struct isoline_stream_waker_t isoline_stream_waker_t;

/**
 * A host's producer of a byte stream a guest reads: serves one read, on the store's thread, writing at most
 * isoline_stream_destination_remaining() bytes. A remaining of 0 is a readiness probe: COMPLETED when bytes
 * are ready, else PENDING.
 * @param outProgress Receives the answer.
 * @return NULL; or an error, which the library takes: the guest's copy traps, the call ends with a
 * HOST_FAILURE trap carrying its message, and the store locks down.
 */
typedef isoline_error_t*(ISOLINE_CALL* isoline_stream_produce_callback_t)(
    void* context,
    isoline_stream_destination_t* destination,
    isoline_stream_finish_t finish,
    isoline_stream_waker_t const* waker,
    isoline_stream_progress_t* outProgress);

/** A host's consumer of a byte stream a guest writes: serves one write, as isoline_stream_produce_callback_t.
 */
typedef isoline_error_t*(ISOLINE_CALL* isoline_stream_consume_callback_t)(
    void* context,
    isoline_stream_source_t* source,
    isoline_stream_finish_t finish,
    isoline_stream_waker_t const* waker,
    isoline_stream_progress_t* outProgress);

/**
 * A host's producer of a byte future (`future<list<u8>>`) a guest reads: serves the read, on the store's
 * thread. It answers COMPLETED with the value (@p outBytes and @p outLength, the producer's, copied before
 * the callback returns), PENDING keeping a copy of the waker, or under ISOLINE_STREAM_FINISH CANCELLED.
 * @return NULL; or an error, as isoline_stream_produce_callback_t's.
 */
typedef isoline_error_t*(ISOLINE_CALL* isoline_future_produce_callback_t)(
    void* context,
    isoline_stream_finish_t finish,
    isoline_stream_waker_t const* waker,
    uint8_t const** outBytes,
    size_t* outLength,
    isoline_stream_progress_t* outProgress);

/**
 * A host's consumer of a byte future a guest writes: takes the value, @p length bytes at @p bytes (lent for
 * the callback), on the store's thread.
 * @return NULL; or an error, as isoline_stream_produce_callback_t's.
 */
typedef isoline_error_t*(ISOLINE_CALL* isoline_future_consume_callback_t)(void* context,
                                                                          uint8_t const* bytes,
                                                                          size_t length);

/** What a host completion's cancel callback (isoline_host_completion_on_cancel()) is called with. */
typedef void(ISOLINE_CALL* isoline_host_cancel_callback_t)(void* context,
                                                           isoline_host_completion_t* completion);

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

    /**
     * Binds the function @p name of the interface to the asynchronous @p start, called with @p context: the
     * call resolves when the host settles the completion @p start receives.
     * @param finalizer Called once with @p context when nothing can call @p start any more: the interface,
     * and every linker and store that defined it, gone. NULL for none. Called also when the binding is
     *        refused.
     * @return NULL; WIT for no such function; INVALID_ARGUMENT for one bound already, or a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_interface_bind_async_func(isoline_component_interface_t* interfaceHandle,
                                                char const* name,
                                                size_t nameLength,
                                                isoline_component_async_func_callback_t start,
                                                void* context,
                                                void(ISOLINE_CALL* finalizer)(void*)) ISOLINE_NOEXCEPT;

    /** Adds a reference to @p completion, from any thread. @return @p completion; NULL for NULL. */
    ISOLINE_API isoline_host_completion_t* ISOLINE_CALL
    isoline_host_completion_copy(isoline_host_completion_t* completion) ISOLINE_NOEXCEPT;

    /**
     * Lets go of one reference to @p completion, from any thread; the last abandons the call if it is
     * unsettled. NULL is nothing to do.
     */
    ISOLINE_API void ISOLINE_CALL isoline_host_completion_release(isoline_host_completion_t* completion)
        ISOLINE_NOEXCEPT;

    /**
     * Settles the call as returned, with the results @p produce builds on the store's thread, once; from any
     * thread. Settled during the start callback, the results are delivered before the call returns to its
     * caller.
     * @param finalizer Called once with @p context when @p produce ran, or never will: the call ended first,
     *        the store is gone, or the settlement was refused. NULL for none.
     * @return NULL, also once the store is gone (nothing then happens); INVALID_ARGUMENT when the call was
     * settled before (unless its cancellation was requested: then the first settlement wins and the rest do
     * nothing), or for a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_host_completion_resolve(isoline_host_completion_t* completion,
                                    isoline_result_producer_t produce,
                                    void* context,
                                    void(ISOLINE_CALL* finalizer)(void*)) ISOLINE_NOEXCEPT;

    /**
     * Settles the call as failed with @p embedderCode, from any thread: it ends with a HOST_FAILURE trap and
     * the store locks down, as for a host function's error.
     * @return NULL, also once the store is gone; INVALID_ARGUMENT as for isoline_host_completion_resolve().
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_host_completion_fail(
        isoline_host_completion_t* completion, uint32_t embedderCode) ISOLINE_NOEXCEPT;

    /**
     * Settles the call as cancelled, as its caller asked, from any thread: only once the cancel callback
     * (isoline_host_completion_on_cancel()) was called, which is how the host learns of the request.
     * @return NULL, also once the store is gone; INVALID_ARGUMENT before the cancel callback was called, as
     * for isoline_host_completion_resolve(), or for NULL.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_host_completion_cancelled(isoline_host_completion_t* completion) ISOLINE_NOEXCEPT;

    /**
     * Has @p callback called on the store's thread, once, when the caller asks for the call's cancellation
     * (isoline_call_cancel(), or a guest's subtask.cancel); if it asked already, in the store's next turn.
     * The host answers with isoline_host_completion_cancelled(), or settles anyway. Any thread. While the
     * callback is registered and has not run, the call cannot be abandoned: the callback holds a reference,
     * the one it is called with, let go of after it ran or once the call ended.
     * @param finalizer Called once with @p context when the callback ran or never will. NULL for none. Called
     *        also when the registration is refused.
     * @return NULL, also once the store is gone; INVALID_ARGUMENT for a second registration, or a NULL
     * argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_host_completion_on_cancel(isoline_host_completion_t* completion,
                                      isoline_host_cancel_callback_t callback,
                                      void* context,
                                      void(ISOLINE_CALL* finalizer)(void*)) ISOLINE_NOEXCEPT;

    /** The bytes the guest's read still takes; 0 for NULL. */
    ISOLINE_API uint32_t ISOLINE_CALL
    isoline_stream_destination_remaining(isoline_stream_destination_t const* destination) ISOLINE_NOEXCEPT;

    /**
     * Writes the first of @p length bytes at @p bytes the guest's read takes, at most its remaining; the
     * producer keeps the rest.
     * @param outWritten Receives how many the guest took.
     * @return NULL; INVALID_ARGUMENT for a NULL argument (NULL bytes with a length of 0 are none).
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_stream_destination_write(isoline_stream_destination_t* destination,
                                     uint8_t const* bytes,
                                     size_t length,
                                     uint32_t* outWritten) ISOLINE_NOEXCEPT;

    /** The bytes the guest's write still offers; 0 for NULL. */
    ISOLINE_API uint32_t ISOLINE_CALL isoline_stream_source_remaining(isoline_stream_source_t const* source)
        ISOLINE_NOEXCEPT;

    /**
     * Reads at most @p capacity of the bytes the guest's write offers into @p bytes.
     * @param outRead Receives how many it read.
     * @return NULL; INVALID_ARGUMENT for a NULL argument (NULL bytes with a capacity of 0 are none).
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_stream_source_read(isoline_stream_source_t* source,
                                                                         uint8_t* bytes,
                                                                         size_t capacity,
                                                                         uint32_t* outRead) ISOLINE_NOEXCEPT;

    /** A copy of @p waker, owned by the caller, for any thread; NULL for NULL, or when out of memory. */
    ISOLINE_API isoline_stream_waker_t* ISOLINE_CALL
    isoline_stream_waker_copy(isoline_stream_waker_t const* waker) ISOLINE_NOEXCEPT;

    /**
     * Has the store ask the producer or consumer again, in the next turn of its loop; from any thread, any
     * number of times, after the store too (nothing then). NULL is nothing to do.
     */
    ISOLINE_API void ISOLINE_CALL isoline_stream_waker_wake(isoline_stream_waker_t const* waker)
        ISOLINE_NOEXCEPT;

    /** Deletes a copy of a waker, on any thread. NULL is nothing to do. */
    ISOLINE_API void ISOLINE_CALL isoline_stream_waker_delete(isoline_stream_waker_t* waker) ISOLINE_NOEXCEPT;

    /**
     * Builds a byte stream (`stream<u8>`) that @p produce serves, called with @p context, as the next value
     * of
     * @p builder: a host function's results, or a call's arguments. The guest that receives it reads what the
     * producer writes. On the store's thread.
     * @param finalizer Called once with @p context when nothing can call @p produce any more: the stream
     * ended, or its store. NULL for none. Called also when the step is refused.
     * @return NULL; VALUE_TYPE_MISMATCH when the next value is no stream; STORE_DELETED; INVALID_ARGUMENT for
     * a NULL argument, or a builder of no store; CALL when the store holds as many host ends as it may.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_value_builder_stream(isoline_component_value_builder_t* builder,
                                           isoline_stream_produce_callback_t produce,
                                           void* context,
                                           void(ISOLINE_CALL* finalizer)(void*)) ISOLINE_NOEXCEPT;

    /**
     * Has @p consume read what the guest writes into the byte stream @p value of @p values (a host function's
     * arguments, or a call's results) names, called with @p context: the host adopts the stream's readable
     * end. Once only for an end. On the store's thread.
     * @param finalizer Called once with @p context when nothing can call @p consume any more. NULL for none.
     *        Called also when the adoption is refused.
     * @return NULL; INVALID_ARGUMENT for a value that is no stream of the values, an end adopted before,
     * values of no store, or a NULL argument; VALUE_TYPE_MISMATCH for a stream of other elements than bytes;
     * STORE_DELETED; CALL when the store holds as many host ends as it may.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_value_stream_consume(isoline_component_values_t const* values,
                                           isoline_component_value_t value,
                                           isoline_stream_consume_callback_t consume,
                                           void* context,
                                           void(ISOLINE_CALL* finalizer)(void*)) ISOLINE_NOEXCEPT;

    /**
     * Builds a byte future (`future<list<u8>>`) that @p produce resolves, as
     * isoline_component_value_builder_stream() builds a stream.
     * @return As isoline_component_value_builder_stream(); VALUE_TYPE_MISMATCH when the next value is no
     * future.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_value_builder_future(isoline_component_value_builder_t* builder,
                                           isoline_future_produce_callback_t produce,
                                           void* context,
                                           void(ISOLINE_CALL* finalizer)(void*)) ISOLINE_NOEXCEPT;

    /**
     * Has @p consume take the value the guest writes into the byte future @p value of @p values names, as
     * isoline_component_value_stream_consume() has a stream read.
     * @return As isoline_component_value_stream_consume(), for a future.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_value_future_consume(isoline_component_values_t const* values,
                                           isoline_component_value_t value,
                                           isoline_future_consume_callback_t consume,
                                           void* context,
                                           void(ISOLINE_CALL* finalizer)(void*)) ISOLINE_NOEXCEPT;

#if defined(__cplusplus)
}
#endif
