/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Functions and traps, beyond what wasm.h can say: calls of any value (v128 included), host functions that
 * reach their caller, errors that say why a call was refused, and traps that say how a call ended.
 *
 * A call that was refused before the guest ran (an argument not of its type, a function of another store, a
 * deleted store) is an error. A call that ran and ended abruptly is a trap: the guest trapped, was
 * interrupted, threw an exception nothing caught, or a host function it called failed. A host function's own
 * trap comes back to whoever called into the guest as the same object (the same pointer), its message intact,
 * however deeply nested the host function ran; a nested call's trap stays with the nested caller unless its
 * host function returns it.
 *
 * Re-entrancy. From inside a host function, on the store's thread, the store may be called again (a nested
 * call, charged against ISOLINE_LIMIT_NESTED_INVOCATIONS), read and written (globals, tables, memories,
 * growth included, host info, references, foreign objects), and deleted: wasm_store_delete() then takes
 * effect when the outermost call into the store returns, and every later call into the store is refused
 * (STORE_DELETED). Instantiating and defining (wasm_instance_new(), wasm_func_new*(), isoline_func_new(),
 * wasm_{memory,table,global}_new()) are refused while a call is in progress (REENTRANT_CALL, or NULL).
 * docs/c-api.md has the table, row by row.
 *
 * A host function must return: it must not unwind or longjmp through Isoline (a C++ exception, Lua's
 * lua_error, a Rust panic). Python's ctypes turns an exception in a callback into a NULL return, which reads
 * as success: wrap callbacks so they return a trap.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <isoline/c/error.h>
#include <isoline/c/export.h>
#include <isoline/c/val.h>

/* After export.h, which gives wasm.h's WASM_API_EXTERN the C API's annotation. */
#include <wasm.h>

/** How a call that ran ended abruptly: one of the ISOLINE_CALL_FAILURE_ constants. */
typedef uint8_t isoline_call_failure_t;

/** How a call ended abruptly. */
enum isoline_call_failure_enum
{
    /** The guest trapped (isoline_trap_code() says why), or a host function ended the call as a trap. */
    ISOLINE_CALL_FAILURE_TRAP,
    /** The store's interrupt stopped the call. */
    ISOLINE_CALL_FAILURE_INTERRUPTED,
    /** A host function the guest called failed: its own trap, or results not of its type. */
    ISOLINE_CALL_FAILURE_HOST_FAILURE,
    /** The guest threw an exception nothing caught (isoline_trap_exception()). */
    ISOLINE_CALL_FAILURE_UNCAUGHT_EXCEPTION,
    /**
     * The call was refused before the guest ran: an argument or the result count not of the function's type,
     * a function of another store, a deleted store; or it ran to its end and a result could not be handed
     * over, which the message says (isoline_func_call()'s RESULT_UNAVAILABLE). Only a wasm_ function, which
     * has no other channel, reports it as a trap.
     */
    ISOLINE_CALL_FAILURE_ARGUMENT_MISMATCH,
    /** A component call refused before its guest ran, its store locked down by an earlier failure. */
    ISOLINE_CALL_FAILURE_LOCKED_DOWN,
    /** A component call that resolved cancelled, as its caller asked: it has no results. */
    ISOLINE_CALL_FAILURE_CANCELLED,
    /** A component call whose store was deleted before it resolved. */
    ISOLINE_CALL_FAILURE_STORE_DELETED,
    /** What isoline_trap_failure() gives for NULL. */
    ISOLINE_CALL_FAILURE_INVALID = 0xFF,
};

/** Why a trap trapped: one of the ISOLINE_TRAP_ constants, stable, in the order of the C++ TrapCode. */
typedef uint8_t isoline_trap_code_t;

/** Why a trap trapped. */
enum isoline_trap_code_enum
{
    /** An unreachable instruction ran. */
    ISOLINE_TRAP_UNREACHABLE,
    /** An integer division or remainder by zero. */
    ISOLINE_TRAP_INTEGER_DIVIDE_BY_ZERO,
    /** A signed division whose quotient does not fit (INT_MIN / -1). */
    ISOLINE_TRAP_INTEGER_OVERFLOW,
    /** A trapping float-to-int conversion of NaN or of a value out of range. */
    ISOLINE_TRAP_INVALID_CONVERSION_TO_INTEGER,
    /** A memory access outside the memory. */
    ISOLINE_TRAP_OUT_OF_BOUNDS_MEMORY_ACCESS,
    /** A table access outside the table. */
    ISOLINE_TRAP_OUT_OF_BOUNDS_TABLE_ACCESS,
    /** A call_indirect through an index past the table's end. */
    ISOLINE_TRAP_UNDEFINED_ELEMENT,
    /** A call_indirect through a null element. */
    ISOLINE_TRAP_UNINITIALIZED_ELEMENT,
    /** A call_indirect to a function of another type. */
    ISOLINE_TRAP_INDIRECT_CALL_TYPE_MISMATCH,
    /** A call_ref or ref.as_non_null of a null reference. */
    ISOLINE_TRAP_NULL_FUNCTION_REFERENCE,
    /** A null reference where the instruction needs one that is not. */
    ISOLINE_TRAP_NULL_REFERENCE,
    /** Past ISOLINE_LIMIT_CALL_DEPTH, _STACK_VALUES or _NESTED_INVOCATIONS, or the native stack's limit. */
    ISOLINE_TRAP_CALL_STACK_EXHAUSTED,
    /** A host trap: what isoline_trap_new_host_trap() makes, its subject the embedder's own. */
    ISOLINE_TRAP_HOST_TRAP,
    /** A throw_ref of a null exception reference. */
    ISOLINE_TRAP_NULL_EXCEPTION_REFERENCE,
    /** A throw past ISOLINE_LIMIT_EXCEPTIONS or ISOLINE_LIMIT_EXCEPTION_VALUES. */
    ISOLINE_TRAP_EXCEPTION_LIMIT_EXCEEDED,
    /** The store's interrupt was raised (isoline_interrupt_handle_interrupt()). */
    ISOLINE_TRAP_INTERRUPTED,
    /** The outermost invocation spent ISOLINE_LIMIT_STEPS. */
    ISOLINE_TRAP_STEP_LIMIT_EXCEEDED,
    /** A compiled entry refused: the system did not report the thread's stack bounds. */
    ISOLINE_TRAP_STACK_BOUNDS_UNAVAILABLE,
    /** An atomic access at an address not a multiple of its width. */
    ISOLINE_TRAP_UNALIGNED_ATOMIC,
    /** memory.atomic.wait32 or wait64 on a memory that is not shared. */
    ISOLINE_TRAP_EXPECTED_SHARED_MEMORY,
    /** A wait past the most agents a shared memory lets wait at once. */
    ISOLINE_TRAP_WAITER_LIMIT_EXCEEDED,
    /** A wait in a store that traps rather than park its thread. */
    ISOLINE_TRAP_WAIT_NOT_ALLOWED,
    /** A ref.cast to a type the reference is not of. */
    ISOLINE_TRAP_CAST_FAILURE,
    /** An array access, fill, copy or init past the array's length. */
    ISOLINE_TRAP_ARRAY_OUT_OF_BOUNDS,
    /** A struct.get or struct.set of a null reference. */
    ISOLINE_TRAP_NULL_STRUCT_REFERENCE,
    /** An array instruction on a null reference. */
    ISOLINE_TRAP_NULL_ARRAY_REFERENCE,
    /** i31.get_s or i31.get_u of a null reference. */
    ISOLINE_TRAP_NULL_I31_REFERENCE,
    /** A GC allocation past ISOLINE_LIMIT_GC_HEAP_BYTES, or host handles past ISOLINE_LIMIT_HOST_ROOTS. */
    ISOLINE_TRAP_ALLOCATION_LIMIT_EXCEEDED,
    /** A heap check found an object header no layout names; no guest can cause it. */
    ISOLINE_TRAP_HEAP_CORRUPTED,
};

/** Why a growth or an allocation was refused: one of the ISOLINE_REFUSAL_ constants. */
typedef uint8_t isoline_refusal_t;

/** Why a growth or an allocation was refused. */
enum isoline_refusal_enum
{
    ISOLINE_REFUSAL_TYPE_MAXIMUM, /**< Past the type's maximum, or what its address type reaches. */
    ISOLINE_REFUSAL_LIMIT, /**< Past the store's limit of all memories' bytes or all tables' elements. */
    ISOLINE_REFUSAL_HOST_MEMORY, /**< The host ran out of memory. */
    ISOLINE_REFUSAL_GUARD,       /**< The embedder's memory has too small a guard region. */
    ISOLINE_REFUSAL_EMBEDDER,    /**< The embedder's allocator refused it. */
};

/**
 * The caller of a host function: what the callback reaches its store and its caller's memory through,
 * borrowed for the one call it is handed to.
 */
typedef struct isoline_caller_t isoline_caller_t;

/**
 * A host function's body (isoline_func_new()).
 * @param context What isoline_func_new() was given.
 * @param caller The caller, borrowed for this call.
 * @param arguments The arguments, of the function's parameters' types, borrowed for this call (a reference
 *        among them stays the library's: copy it to keep it).
 * @param results One per result, each of its result's kind and zero (a null reference) until the callback
 *        writes it; a reference written there passes to the library.
 * @return NULL, or a trap, owned by the library from then on, which ends the call: whoever called into the
 *         guest receives that same trap.
 */
typedef wasm_trap_t*(ISOLINE_CALL* isoline_func_callback_t)(void* context,
                                                            isoline_caller_t* caller,
                                                            isoline_val_t const* arguments,
                                                            size_t argumentCount,
                                                            isoline_val_t* results,
                                                            size_t resultCount);

#if defined(__cplusplus)
extern "C"
{
#endif

    /**
     * Makes a host function of @p store, of the type @p type, whose body is @p callback.
     * @param finalizer Finalizes @p context once: when the store is deleted, or at once, when no function is
     *        made; NULL for none.
     * @param outFunc Receives the function, owned by the caller; untouched on an error.
     * @return NULL; INVALID_ARGUMENT for NULL or a type naming a concrete heap (a module's own type index),
     *         with its InvalidTypeReason detail; LIMIT_EXCEEDED; REENTRANT_CALL while a call into the store
     * is in progress; STORE_DELETED.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_func_new(wasm_store_t* store,
                                                               wasm_functype_t const* type,
                                                               isoline_func_callback_t callback,
                                                               void* context,
                                                               void(ISOLINE_CALL* finalizer)(void*),
                                                               wasm_func_t** outFunc) ISOLINE_NOEXCEPT;

    /**
     * Calls @p func with @p arguments, of any value, v128 included.
     * @param arguments One per parameter, of its kind; their references stay the caller's.
     * @param results Receives one value per result; a reference among them is the caller's, to delete
     *        (isoline_val_delete()). Untouched when the call fails.
     * @param outTrap Receives the trap the call ended with, owned by the caller; NULL when it returned.
     *        When @p outTrap is NULL, a call that ended abruptly is an error of code CALL, which holds the
     *        trap (isoline_error_trap()).
     * @return NULL when the call ran (to its end, or to the trap @p outTrap receives); else why it was
     * refused before the guest ran: VALUE_MISMATCH (an argument not of its type, or of another store),
     *         INVALID_ARGUMENT (NULL, a count not the type's, a nonzero reserved byte), UNSUPPORTED_VALUE,
     *         FOREIGN_STORE, STORE_DELETED; or RESULT_UNAVAILABLE when the guest ran to its end and a result
     *         could not be handed over, its cause saying why (LIMIT_EXCEEDED: a result needing a host root
     *         past ISOLINE_LIMIT_HOST_ROOTS), @p results then untouched.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_func_call(wasm_func_t const* func,
                                                                isoline_val_t const* arguments,
                                                                size_t argumentCount,
                                                                isoline_val_t* results,
                                                                size_t resultCount,
                                                                wasm_trap_t** outTrap) ISOLINE_NOEXCEPT;

    /**
     * Calls @p func from inside a host function, as isoline_func_call() does: a nested call of the caller's
     * store, whose trap stays this caller's unless the host function returns it.
     * @return As isoline_func_call(); FOREIGN_STORE for a function of another store than the caller's.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_caller_invoke(isoline_caller_t* caller,
                                                                    wasm_func_t const* func,
                                                                    isoline_val_t const* arguments,
                                                                    size_t argumentCount,
                                                                    isoline_val_t* results,
                                                                    size_t resultCount,
                                                                    wasm_trap_t** outTrap) ISOLINE_NOEXCEPT;

    /**
     * The bytes of the memory @p index of the instance whose code called the host function.
     * @param outData Receives them, valid until the next grow of the memory or call into the store.
     * @param outSize Receives their count.
     * @return NULL; OUT_OF_BOUNDS when the caller has no such memory, is no instance (the embedder called the
     *         host function), or the memory is shared; INVALID_ARGUMENT for NULL.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_caller_memory(isoline_caller_t* caller,
                                                                    uint32_t index,
                                                                    uint8_t** outData,
                                                                    size_t* outSize) ISOLINE_NOEXCEPT;

    /**
     * Makes a host trap: what a host function returns to end the call as a trap of code
     * ISOLINE_TRAP_HOST_TRAP whose subject is @p subject, the embedder's own (WASI's proc_exit, its exit
     * code). Every engine hands it back unchanged.
     * @return The trap, owned by the caller; NULL for a NULL store or out of host memory.
     */
    ISOLINE_API wasm_trap_t* ISOLINE_CALL isoline_trap_new_host_trap(wasm_store_t* store,
                                                                     uint32_t subject) ISOLINE_NOEXCEPT;

    /**
     * How the call @p trap ended did: ISOLINE_CALL_FAILURE_HOST_FAILURE for a trap a host function made with
     * wasm_trap_new(); ISOLINE_CALL_FAILURE_INVALID for NULL.
     */
    ISOLINE_API isoline_call_failure_t ISOLINE_CALL isoline_trap_failure(wasm_trap_t const* trap)
        ISOLINE_NOEXCEPT;

    /**
     * Why @p trap trapped.
     * @param outCode Receives the code.
     * @param outSubject Receives the index or subject the trap names (call_indirect's element, a host trap's
     *        subject), or UINT32_MAX when it names none; NULL when not wanted.
     * @return Whether @p trap carries a code (failures TRAP and INTERRUPTED); false for NULL.
     */
    ISOLINE_API bool ISOLINE_CALL isoline_trap_code(wasm_trap_t const* trap,
                                                    isoline_trap_code_t* outCode,
                                                    uint32_t* outSubject) ISOLINE_NOEXCEPT;

    /**
     * The first memory.grow and table.grow the call refused, which may be why the guest gave up.
     * @param outMemory Receives the memory growth's refusal; NULL when not wanted.
     * @param outTable Receives the table growth's refusal; NULL when not wanted.
     * @return Whether either was refused, each that was written; false for NULL.
     */
    ISOLINE_API bool ISOLINE_CALL isoline_trap_refused_growth(wasm_trap_t const* trap,
                                                              isoline_refusal_t* outMemory,
                                                              isoline_refusal_t* outTable) ISOLINE_NOEXCEPT;

    /**
     * The exception nothing caught, of a trap of failure ISOLINE_CALL_FAILURE_UNCAUGHT_EXCEPTION.
     * @param outTag Receives its tag's address in the store: one number per tag, as the C++ API numbers tags.
     * @param payload Receives up to @p payloadCapacity of its values, each the caller's
     *        (isoline_val_delete()); NULL with @p payloadCapacity 0 for none. A GC object among them lives as
     *        long as the trap does, rooted against ISOLINE_LIMIT_HOST_ROOTS meanwhile; one the store refused
     * a root when the call ended reads back as a null of its kind. Untouched out of host memory.
     * @param outPayloadCount Receives how many values it carries, however many were written.
     * @return Whether @p trap is of an uncaught exception; false for NULL, once its store is deleted, and out
     *         of host memory.
     */
    ISOLINE_API bool ISOLINE_CALL isoline_trap_exception(wasm_trap_t const* trap,
                                                         uint32_t* outTag,
                                                         isoline_val_t* payload,
                                                         size_t payloadCapacity,
                                                         size_t* outPayloadCount) ISOLINE_NOEXCEPT;

    /**
     * The trap an error of code CALL holds, borrowed for as long as @p error lives.
     * @return Whether it holds one, written to @p outTrap; false for any other error and for NULL.
     */
    ISOLINE_API bool ISOLINE_CALL isoline_error_trap(isoline_error_t const* error,
                                                     wasm_trap_t const** outTrap) ISOLINE_NOEXCEPT;

    /**
     * The refusal an error of code GROWTH_REFUSED or ALLOCATION_FAILURE names.
     * @return Whether it names one, written to @p outRefusal; false for any other error and for NULL.
     */
    ISOLINE_API bool ISOLINE_CALL isoline_error_refusal(isoline_error_t const* error,
                                                        isoline_refusal_t* outRefusal) ISOLINE_NOEXCEPT;

#if defined(__cplusplus)
}
#endif
