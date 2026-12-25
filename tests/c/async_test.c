/* SPDX-License-Identifier: Apache-2.0 */
/* A component store's own loop and async calls as a C program sees them, through the shared library (the P17b
 * amendment's Tasks 5+6 and 7): a call started without waiting that returns at once and is taken after
 * run_until, a turn of an idle store, a wake callback finalized once the options and the store are gone, a
 * call handle outliving its store, and NULL arguments refused; and calls awaiting a C host's asynchronous
 * function (slow.wat): settled from another thread, which wakes the store's embedder, a run_until that times
 * out, a turn that awaits the host, an interrupt from another thread ending the wait (that it runs no
 * embedder code is src/isoline/c/ComponentAsync_test.cpp's to show, which tells the store's thread from the
 * others), a cancellation answered, a completion released unsettled, a second settlement refused, and the
 * loop refused from inside the host.
 *
 * The components are tests/c/data/components/<name>.wat, compiled at build time into ISOLINE_C_COMPONENT_DIR.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <isoline/c/isoline.h>

#define C_TEST_SUITE "async"
#define C_TEST_CASES(X)                   \
    X(syncExportCompletesThroughRunUntil) \
    X(tickOfIdleStore)                    \
    X(wakeFinalizerAfterOptionsAndStore)  \
    X(handleAfterStoreDeleteRefused)      \
    X(nullArgumentsRefused)               \
    X(hostResolvesFromOtherThread)        \
    X(runUntilTimesOut)                   \
    X(tickReportsAwaitingHost)            \
    X(interruptEndsRunUntil)              \
    X(cancelAnswered)                     \
    X(releasedUnsettledAbandons)          \
    X(secondSettleRefused)                \
    X(loopInsideHostRefused)
#include "IsolineCTest.h"
#include "ThreadShim.h"

#if !defined(ISOLINE_C_COMPONENT_DIR)
    #error "ISOLINE_C_COMPONENT_DIR names the directory of the compiled test components"
#endif

/* The code of @p error, which it deletes; 0 for none. */
static isoline_error_code_t c_test_code_of(isoline_error_t* error)
{
    isoline_error_code_t const code = error == NULL ? 0 : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/* The compiled component @p name loaded with @p engine; NULL when it does not load. */
static isoline_component_t* c_test_component(wasm_engine_t* engine, char const* name)
{
    char path[1024];
    FILE* file = NULL;
    long size = 0;
    uint8_t* bytes = NULL;
    isoline_component_t* component = NULL;
    snprintf(path, sizeof path, "%s/%s.wasm", ISOLINE_C_COMPONENT_DIR, name);
    file = c_test_open_read(path);
    if (file == NULL)
        return NULL;
    if (fseek(file, 0, SEEK_END) == 0 && (size = ftell(file)) > 0 && fseek(file, 0, SEEK_SET) == 0)
    {
        bytes = (uint8_t*) malloc((size_t) size);
        if (bytes != NULL && fread(bytes, 1, (size_t) size, file) == (size_t) size)
            isoline_error_delete(isoline_component_new(engine, NULL, bytes, (size_t) size, &component));
    }
    free(bytes);
    fclose(file);
    return component;
}

/* echo.wat in a store, and its echo-u64. */
typedef struct c_test_rig_t
{
    wasm_engine_t* engine;
    isoline_component_t* component;
    isoline_component_linker_t* linker;
    isoline_component_store_t* store;
    isoline_component_instance_t* instance;
    isoline_component_func_t* echo;
} c_test_rig_t;

static c_test_rig_t c_test_rig(void)
{
    c_test_rig_t rig = { NULL, NULL, NULL, NULL, NULL, NULL };
    rig.engine = wasm_engine_new();
    rig.component = c_test_component(rig.engine, "echo");
    isoline_error_delete(isoline_component_linker_new(NULL, &rig.linker));
    isoline_error_delete(isoline_component_store_new(rig.engine, NULL, &rig.store));
    if (rig.component != NULL)
        isoline_error_delete(
            isoline_component_instantiate(rig.store, rig.component, rig.linker, &rig.instance));
    if (rig.instance != NULL)
        isoline_error_delete(isoline_component_instance_func(rig.instance, "echo-u64", 8, &rig.echo));
    return rig;
}

static void c_test_rig_delete(c_test_rig_t* rig)
{
    isoline_component_func_delete(rig->echo);
    isoline_component_instance_delete(rig->instance);
    isoline_component_store_delete(rig->store);
    isoline_component_linker_delete(rig->linker);
    isoline_component_delete(rig->component);
    wasm_engine_delete(rig->engine);
}

/* Starts echo-u64 with @p x; NULL when it did not start. */
static isoline_call_t* c_test_echo_async(c_test_rig_t const* rig, uint64_t x)
{
    isoline_component_value_builder_t* builder = NULL;
    isoline_component_values_t* arguments = NULL;
    isoline_call_t* call = NULL;
    isoline_error_delete(isoline_component_func_arguments(rig->echo, &builder));
    isoline_error_delete(isoline_component_value_builder_scalar(builder, x));
    isoline_error_delete(isoline_component_value_builder_finish(builder, &arguments));
    isoline_error_delete(isoline_component_func_call_async(rig->echo, arguments, &call, NULL));
    isoline_component_values_delete(arguments);
    isoline_component_value_builder_delete(builder);
    return call;
}

typedef struct c_test_wakes_t
{
    int wakes;
    int finalized;
} c_test_wakes_t;

static void ISOLINE_CALL c_test_wake(void* context)
{
    ++((c_test_wakes_t*) context)->wakes;
}

static void ISOLINE_CALL c_test_finalize(void* context)
{
    ++((c_test_wakes_t*) context)->finalized;
}

ISOLINE_TEST_CASE(syncExportCompletesThroughRunUntil)
{
    c_test_rig_t rig = c_test_rig();
    isoline_call_t* call = NULL;
    isoline_run_outcome_t outcome = 0xFF;
    isoline_component_values_t* results = NULL;
    wasm_trap_t* trap = NULL;
    isoline_component_value_t root = { 0, 0 };
    REQUIRE(rig.echo != NULL);
    call = c_test_echo_async(&rig, 0x1234567890ULL);
    REQUIRE(call != NULL);
    /* A synchronous callee runs to its end at once. */
    CHECK(isoline_call_state(call) == ISOLINE_CALL_RETURNED);
    REQUIRE(isoline_component_store_run_until(rig.store, call, 0, &outcome) == NULL);
    CHECK(outcome == ISOLINE_RUN_DONE);
    REQUIRE(isoline_call_take_results(call, &results, &trap) == NULL);
    CHECK(trap == NULL);
    REQUIRE(isoline_component_values_root(results, 0, &root) == NULL);
    CHECK(isoline_component_value_scalar_bits(results, root) == 0x1234567890ULL);
    isoline_component_values_delete(results);
    isoline_call_delete(call);
    c_test_rig_delete(&rig);
}

ISOLINE_TEST_CASE(tickOfIdleStore)
{
    c_test_rig_t rig = c_test_rig();
    isoline_tick_result_t result = 0xFF;
    REQUIRE(isoline_component_store_tick(rig.store, &result) == NULL);
    CHECK(result == ISOLINE_TICK_IDLE);
    c_test_rig_delete(&rig);
}

ISOLINE_TEST_CASE(wakeFinalizerAfterOptionsAndStore)
{
    c_test_wakes_t wakes = { 0, 0 };
    wasm_engine_t* const engine = wasm_engine_new();
    isoline_component_store_options_t* options = NULL;
    isoline_component_store_t* store = NULL;
    REQUIRE(isoline_component_store_options_new(&options) == NULL);
    REQUIRE(isoline_component_store_options_set_wake_callback(options, c_test_wake, &wakes, c_test_finalize)
            == NULL);
    REQUIRE(isoline_component_store_new(engine, options, &store) == NULL);
    isoline_component_store_options_delete(options);
    CHECK(wakes.finalized == 0);
    isoline_component_store_delete(store);
    CHECK(wakes.finalized == 1);
    /* A NULL callback is none: its finalizer runs at once. */
    REQUIRE(isoline_component_store_options_new(&options) == NULL);
    REQUIRE(isoline_component_store_options_set_wake_callback(options, NULL, &wakes, c_test_finalize)
            == NULL);
    CHECK(wakes.finalized == 2);
    isoline_component_store_options_delete(options);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(handleAfterStoreDeleteRefused)
{
    c_test_rig_t rig = c_test_rig();
    isoline_call_t* call = NULL;
    isoline_component_values_t* results = NULL;
    REQUIRE(rig.echo != NULL);
    call = c_test_echo_async(&rig, 1);
    REQUIRE(call != NULL);
    isoline_component_store_delete(rig.store);
    rig.store = NULL;
    CHECK(isoline_call_state(call) == ISOLINE_CALL_FAILED);
    CHECK(c_test_code_of(isoline_call_take_results(call, &results, NULL)) == ISOLINE_ERROR_STORE_DELETED);
    CHECK(c_test_code_of(isoline_call_cancel(call)) == ISOLINE_ERROR_STORE_DELETED);
    isoline_call_delete(call);
    c_test_rig_delete(&rig);
}

ISOLINE_TEST_CASE(nullArgumentsRefused)
{
    c_test_rig_t rig = c_test_rig();
    isoline_tick_result_t result = 0;
    isoline_run_outcome_t outcome = 0;
    isoline_call_t* call = NULL;
    REQUIRE(rig.echo != NULL);
    CHECK(c_test_code_of(isoline_component_store_tick(NULL, &result)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_component_store_tick(rig.store, NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_component_store_run_until(rig.store, NULL, 0, &outcome))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_component_func_call_async(rig.echo, NULL, &call, NULL))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(call == NULL);
    CHECK(c_test_code_of(isoline_component_func_call_async(NULL, NULL, &call, NULL))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_component_store_options_set_wake_callback(NULL, NULL, NULL, NULL))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(isoline_call_state(NULL) == ISOLINE_CALL_FAILED);
    CHECK(c_test_code_of(isoline_call_take_results(NULL, NULL, NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_call_cancel(NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    isoline_call_delete(NULL);
    c_test_rig_delete(&rig);
}

/* --- a C host's asynchronous function ------------------------------------------------------------------- */

static char const c_test_host_wit[] = "package local:host;\n"
                                      "interface api {\n"
                                      "  slow: async func(x: u32) -> u32;\n"
                                      "}\n";

/* What slow's start does with its completion. */
typedef enum c_test_start_mode_t
{
    C_TEST_KEEP,            /* keeps it for the test */
    C_TEST_RELEASE,         /* releases it unsettled */
    C_TEST_SETTLE_TWICE,    /* resolves it, then tries again */
    C_TEST_WATCH_CANCEL,    /* registers a cancel callback that answers cancelled(), and keeps it */
    C_TEST_RUN_LOOP_INSIDE, /* ticks and runs the store from inside, then keeps it */
} c_test_start_mode_t;

/* slow.wat in a store whose `slow` is the host's, and what its start saw. */
typedef struct c_test_host_rig_t
{
    wasm_engine_t* engine;
    isoline_component_t* component;
    isoline_component_interface_t* host;
    isoline_component_linker_t* linker;
    isoline_component_store_options_t* options;
    isoline_component_store_t* store;
    isoline_component_instance_t* instance;
    isoline_component_func_t* slow;
    c_test_start_mode_t start;
    isoline_host_completion_t* kept;     /* the completion kept */
    uint32_t argument;                   /* what slow was called with */
    isoline_error_code_t second;         /* what a second settlement gave */
    isoline_error_code_t tickInside;     /* what a tick from inside gave */
    isoline_error_code_t runInside;      /* what a run_until from inside gave */
    int cancels;                         /* cancel callbacks run */
    isoline_error_code_t cancelAnswered; /* what the cancel callback's cancelled() gave */
    long wakes;                          /* wake callbacks run, counted through ThreadShim.h */
    isoline_call_t* earlier;             /* a call of the store, which run_until is asked for from inside */
} c_test_host_rig_t;

static isoline_error_t* ISOLINE_CALL c_test_produce(void* context, isoline_component_value_builder_t* results)
{
    return isoline_component_value_builder_scalar(results, *(uint32_t const*) context + 1);
}

static void ISOLINE_CALL c_test_on_cancel(void* context, isoline_host_completion_t* completion)
{
    c_test_host_rig_t* const rig = (c_test_host_rig_t*) context;
    ++rig->cancels;
    rig->cancelAnswered = c_test_code_of(isoline_host_completion_cancelled(completion));
}

static void ISOLINE_CALL c_test_slow_start(void* context,
                                           isoline_component_caller_t* caller,
                                           isoline_component_values_t const* arguments,
                                           isoline_host_completion_t* completion)
{
    c_test_host_rig_t* const rig = (c_test_host_rig_t*) context;
    isoline_component_value_t root = { 0, 0 };
    isoline_tick_result_t tick = 0;
    isoline_run_outcome_t outcome = 0;
    (void) caller;
    isoline_error_delete(isoline_component_values_root(arguments, 0, &root));
    rig->argument = (uint32_t) isoline_component_value_scalar_bits(arguments, root);
    switch (rig->start)
    {
        case C_TEST_RELEASE: isoline_host_completion_release(completion); return;
        case C_TEST_SETTLE_TWICE:
            isoline_error_delete(
                isoline_host_completion_resolve(completion, c_test_produce, &rig->argument, NULL));
            rig->second = c_test_code_of(isoline_host_completion_fail(completion, 1));
            isoline_host_completion_release(completion);
            return;
        case C_TEST_WATCH_CANCEL:
            isoline_error_delete(isoline_host_completion_on_cancel(completion, c_test_on_cancel, rig, NULL));
            break;
        case C_TEST_RUN_LOOP_INSIDE:
            rig->tickInside = c_test_code_of(isoline_component_store_tick(rig->store, &tick));
            rig->runInside =
                c_test_code_of(isoline_component_store_run_until(rig->store, rig->earlier, 0, &outcome));
            isoline_host_completion_release(completion);
            return;
        case C_TEST_KEEP: break;
    }
    rig->kept = completion;
}

static void ISOLINE_CALL c_test_host_wake(void* context)
{
    c_test_host_rig_t* const rig = (c_test_host_rig_t*) context;
    c_test_counter_increment(&rig->wakes);
}

static void c_test_host_rig(c_test_host_rig_t* rig, c_test_start_mode_t start)
{
    memset(rig, 0, sizeof *rig);
    rig->start = start;
    rig->cancelAnswered = 0xFF;
    rig->engine = wasm_engine_new();
    rig->component = c_test_component(rig->engine, "slow");
    isoline_error_delete(isoline_component_interface_new(
        c_test_host_wit, sizeof c_test_host_wit - 1, "local:host/api", 14, &rig->host));
    isoline_error_delete(
        isoline_component_interface_bind_async_func(rig->host, "slow", 4, c_test_slow_start, rig, NULL));
    isoline_error_delete(isoline_component_linker_new(NULL, &rig->linker));
    isoline_error_delete(isoline_component_linker_define_interface(rig->linker, rig->host));
    isoline_error_delete(isoline_component_store_options_new(&rig->options));
    isoline_error_delete(
        isoline_component_store_options_set_wake_callback(rig->options, c_test_host_wake, rig, NULL));
    isoline_error_delete(isoline_component_store_new(rig->engine, rig->options, &rig->store));
    if (rig->component != NULL)
        isoline_error_delete(
            isoline_component_instantiate(rig->store, rig->component, rig->linker, &rig->instance));
    if (rig->instance != NULL)
        isoline_error_delete(isoline_component_instance_func(rig->instance, "slow", 4, &rig->slow));
}

static void c_test_host_rig_delete(c_test_host_rig_t* rig)
{
    isoline_host_completion_release(rig->kept);
    isoline_component_func_delete(rig->slow);
    isoline_component_instance_delete(rig->instance);
    isoline_component_store_delete(rig->store);
    isoline_component_store_options_delete(rig->options);
    isoline_component_linker_delete(rig->linker);
    isoline_component_interface_delete(rig->host);
    isoline_component_delete(rig->component);
    wasm_engine_delete(rig->engine);
}

/* Starts slow with @p x; NULL when it did not start. */
static isoline_call_t* c_test_slow_async(c_test_host_rig_t const* rig, uint32_t x)
{
    isoline_component_value_builder_t* builder = NULL;
    isoline_component_values_t* arguments = NULL;
    isoline_call_t* call = NULL;
    isoline_error_delete(isoline_component_func_arguments(rig->slow, &builder));
    isoline_error_delete(isoline_component_value_builder_scalar(builder, x));
    isoline_error_delete(isoline_component_value_builder_finish(builder, &arguments));
    isoline_error_delete(isoline_component_func_call_async(rig->slow, arguments, &call, NULL));
    isoline_component_values_delete(arguments);
    isoline_component_value_builder_delete(builder);
    return call;
}

/* The u32 result of @p call; 0 when it has none. */
static uint32_t c_test_result_of(isoline_call_t* call)
{
    isoline_component_values_t* results = NULL;
    isoline_component_value_t root = { 0, 0 };
    uint32_t value = 0;
    if (isoline_call_take_results(call, &results, NULL) != NULL || results == NULL)
        return 0;
    if (isoline_component_values_root(results, 0, &root) == NULL)
        value = (uint32_t) isoline_component_value_scalar_bits(results, root);
    isoline_component_values_delete(results);
    return value;
}

/* The failure of the trap an error of code CALL holds, which it deletes; 0 for another error. */
static isoline_call_failure_t c_test_trap_failure_of(isoline_error_t* error)
{
    wasm_trap_t const* trap = NULL;
    isoline_call_failure_t const failure =
        error != NULL && isoline_error_trap(error, &trap) ? isoline_trap_failure(trap) : 0;
    isoline_error_delete(error);
    return failure;
}

/* Ten seconds, the most a test waits for the store. */
#define C_TEST_DEADLINE_NANOSECONDS 10000000000ULL

static void c_test_resolve_later(void* context)
{
    c_test_host_rig_t* const rig = (c_test_host_rig_t*) context;
    c_test_sleep_ms(20);
    isoline_error_delete(isoline_host_completion_resolve(rig->kept, c_test_produce, &rig->argument, NULL));
}

ISOLINE_TEST_CASE(hostResolvesFromOtherThread)
{
    c_test_host_rig_t rig;
    isoline_call_t* call = NULL;
    isoline_run_outcome_t outcome = 0xFF;
    c_test_thread_t thread;
    c_test_host_rig(&rig, C_TEST_KEEP);
    REQUIRE(rig.slow != NULL);
    call = c_test_slow_async(&rig, 41);
    REQUIRE(call != NULL);
    REQUIRE(rig.kept != NULL);
    c_test_watchdog_start(30, "hostResolvesFromOtherThread");
    REQUIRE(c_test_thread_start(&thread, c_test_resolve_later, &rig) == 0);
    REQUIRE(isoline_component_store_run_until(rig.store, call, C_TEST_DEADLINE_NANOSECONDS, &outcome)
            == NULL);
    c_test_thread_join(&thread);
    c_test_watchdog_stop();
    CHECK(outcome == ISOLINE_RUN_DONE);
    CHECK(c_test_result_of(call) == 42);
    /* The settlement from the other thread told the embedder. */
    CHECK(c_test_counter_load(&rig.wakes) > 0);
    isoline_call_delete(call);
    c_test_host_rig_delete(&rig);
}

ISOLINE_TEST_CASE(runUntilTimesOut)
{
    c_test_host_rig_t rig;
    isoline_call_t* call = NULL;
    isoline_run_outcome_t outcome = 0xFF;
    c_test_host_rig(&rig, C_TEST_KEEP);
    REQUIRE(rig.slow != NULL);
    call = c_test_slow_async(&rig, 1);
    REQUIRE(call != NULL);
    REQUIRE(isoline_component_store_run_until(rig.store, call, 20000000ULL, &outcome) == NULL);
    CHECK(outcome == ISOLINE_RUN_TIMED_OUT);
    CHECK(isoline_call_state(call) == ISOLINE_CALL_RUNNING);
    /* The store lives on: the settlement resolves the call. */
    REQUIRE(isoline_host_completion_resolve(rig.kept, c_test_produce, &rig.argument, NULL) == NULL);
    REQUIRE(isoline_component_store_run_until(rig.store, call, C_TEST_DEADLINE_NANOSECONDS, &outcome)
            == NULL);
    CHECK(outcome == ISOLINE_RUN_DONE);
    CHECK(c_test_result_of(call) == 2);
    isoline_call_delete(call);
    c_test_host_rig_delete(&rig);
}

ISOLINE_TEST_CASE(tickReportsAwaitingHost)
{
    c_test_host_rig_t rig;
    isoline_call_t* call = NULL;
    isoline_tick_result_t result = 0xFF;
    c_test_host_rig(&rig, C_TEST_KEEP);
    REQUIRE(rig.slow != NULL);
    call = c_test_slow_async(&rig, 1);
    REQUIRE(call != NULL);
    REQUIRE(isoline_component_store_tick(rig.store, &result) == NULL);
    CHECK(result == ISOLINE_TICK_AWAITING_HOST);
    isoline_call_delete(call);
    c_test_host_rig_delete(&rig);
}

static void c_test_interrupt_later(void* context)
{
    c_test_sleep_ms(20);
    isoline_interrupt_handle_interrupt((isoline_interrupt_handle_t*) context);
}

ISOLINE_TEST_CASE(interruptEndsRunUntil)
{
    c_test_host_rig_t rig;
    isoline_call_t* call = NULL;
    isoline_run_outcome_t outcome = 0xFF;
    isoline_interrupt_handle_t* handle = NULL;
    c_test_thread_t thread;
    c_test_host_rig(&rig, C_TEST_KEEP);
    REQUIRE(rig.slow != NULL);
    call = c_test_slow_async(&rig, 1);
    REQUIRE(call != NULL);
    handle = isoline_component_store_interrupt_handle(rig.store);
    REQUIRE(handle != NULL);
    c_test_watchdog_start(30, "interruptEndsRunUntil");
    REQUIRE(c_test_thread_start(&thread, c_test_interrupt_later, handle) == 0);
    CHECK(c_test_trap_failure_of(
              isoline_component_store_run_until(rig.store, call, C_TEST_DEADLINE_NANOSECONDS, &outcome))
          == ISOLINE_CALL_FAILURE_INTERRUPTED);
    c_test_thread_join(&thread);
    c_test_watchdog_stop();
    CHECK(isoline_component_store_lockdown_state(rig.store) == ISOLINE_STORE_LOCKED_DOWN);
    isoline_interrupt_handle_delete(handle);
    isoline_call_delete(call);
    c_test_host_rig_delete(&rig);
}

ISOLINE_TEST_CASE(cancelAnswered)
{
    c_test_host_rig_t rig;
    isoline_call_t* call = NULL;
    isoline_run_outcome_t outcome = 0xFF;
    c_test_host_rig(&rig, C_TEST_WATCH_CANCEL);
    REQUIRE(rig.slow != NULL);
    call = c_test_slow_async(&rig, 1);
    REQUIRE(call != NULL);
    REQUIRE(isoline_call_cancel(call) == NULL);
    CHECK(rig.cancels == 1);
    CHECK(rig.cancelAnswered == 0);
    REQUIRE(isoline_component_store_run_until(rig.store, call, C_TEST_DEADLINE_NANOSECONDS, &outcome)
            == NULL);
    CHECK(outcome == ISOLINE_RUN_DONE);
    CHECK(isoline_call_state(call) == ISOLINE_CALL_CANCELLED);
    isoline_call_delete(call);
    c_test_host_rig_delete(&rig);
}

ISOLINE_TEST_CASE(releasedUnsettledAbandons)
{
    c_test_host_rig_t rig;
    isoline_call_t* call = NULL;
    isoline_run_outcome_t outcome = 0xFF;
    c_test_host_rig(&rig, C_TEST_RELEASE);
    REQUIRE(rig.slow != NULL);
    call = c_test_slow_async(&rig, 1);
    REQUIRE(call != NULL);
    REQUIRE(isoline_component_store_run_until(rig.store, call, C_TEST_DEADLINE_NANOSECONDS, &outcome)
            == NULL);
    CHECK(outcome == ISOLINE_RUN_IDLE);
    CHECK(isoline_call_state(call) == ISOLINE_CALL_RUNNING);
    isoline_call_delete(call);
    c_test_host_rig_delete(&rig);
}

ISOLINE_TEST_CASE(secondSettleRefused)
{
    c_test_host_rig_t rig;
    isoline_call_t* call = NULL;
    isoline_run_outcome_t outcome = 0xFF;
    c_test_host_rig(&rig, C_TEST_SETTLE_TWICE);
    REQUIRE(rig.slow != NULL);
    call = c_test_slow_async(&rig, 6);
    REQUIRE(call != NULL);
    CHECK(rig.second == ISOLINE_ERROR_INVALID_ARGUMENT);
    REQUIRE(isoline_component_store_run_until(rig.store, call, C_TEST_DEADLINE_NANOSECONDS, &outcome)
            == NULL);
    CHECK(outcome == ISOLINE_RUN_DONE);
    CHECK(c_test_result_of(call) == 7);
    isoline_call_delete(call);
    c_test_host_rig_delete(&rig);
}

ISOLINE_TEST_CASE(loopInsideHostRefused)
{
    c_test_host_rig_t rig;
    isoline_call_t* call = NULL;
    c_test_host_rig(&rig, C_TEST_KEEP);
    REQUIRE(rig.slow != NULL);
    rig.earlier = c_test_slow_async(&rig, 1);
    REQUIRE(rig.earlier != NULL);
    rig.start = C_TEST_RUN_LOOP_INSIDE;
    call = c_test_slow_async(&rig, 2);
    REQUIRE(call != NULL);
    CHECK(rig.tickInside == ISOLINE_ERROR_REENTRANT_CALL);
    CHECK(rig.runInside == ISOLINE_ERROR_REENTRANT_CALL);
    isoline_call_delete(call);
    isoline_call_delete(rig.earlier);
    c_test_host_rig_delete(&rig);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
