/* SPDX-License-Identifier: Apache-2.0 */
/* A component store's own loop and async calls as a C program sees them, through the shared library (the P17b
 * amendment's Tasks 5+6): a call started without waiting that returns at once and is taken after run_until, a
 * turn of an idle store, a wake callback finalized once the options and the store are gone, a call handle
 * outliving its store, and NULL arguments refused. The calls awaiting the host (timeouts, wakes from another
 * thread, interrupts, cancellation, re-entrancy) are src/isoline/c/ComponentAsync_test.cpp until C hosts make
 * async functions.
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
    X(wakeFinalizerAfterOptionsAndStore) X(handleAfterStoreDeleteRefused) X(nullArgumentsRefused)
#include "IsolineCTest.h"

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
    file = fopen(path, "rb");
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

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
