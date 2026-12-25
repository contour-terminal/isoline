/* SPDX-License-Identifier: Apache-2.0 */
/*
 * wasi.h from C (plan P17b Task 10): grants, options with callback standard streams, a WASI host and a store
 * of it running a wasi:cli/command (command-hello.wat) on the host's loop.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <isoline/c/isoline.h>

#define C_TEST_SUITE "wasi"
#define C_TEST_CASES(X)            \
    X(stdoutCallbackReceivesBytes) \
    X(missingPreopenIsSetupError)  \
    X(limitKeysChecked)            \
    X(storeRunUntilRefused)        \
    X(nullArgumentsRefused)
#include "IsolineCTest.h"

#if !defined(ISOLINE_C_COMPONENT_DIR)
    #error "ISOLINE_C_COMPONENT_DIR names the directory of the compiled test components"
#endif

static isoline_error_code_t c_test_code_of(isoline_error_t* error)
{
    isoline_error_code_t const code = error == NULL ? 0 : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/* The features a wasi:cli/command needs. */
static isoline_component_options_t* c_test_wasi_features(void)
{
    static isoline_component_feature_t const features[] = {
        ISOLINE_COMPONENT_FEATURE_ASYNC,          ISOLINE_COMPONENT_FEATURE_MAP,
        ISOLINE_COMPONENT_FEATURE_IMPLEMENTS,     ISOLINE_COMPONENT_FEATURE_MORE_ASYNC_BUILTINS,
        ISOLINE_COMPONENT_FEATURE_STACKFUL_ASYNC, ISOLINE_COMPONENT_FEATURE_ERROR_CONTEXT,
    };
    isoline_component_options_t* options = NULL;
    size_t index = 0;
    isoline_error_delete(isoline_component_options_new(&options));
    for (index = 0; options != NULL && index < sizeof features / sizeof features[0]; ++index)
        isoline_error_delete(
            isoline_component_options_set_feature(options, features[index], ISOLINE_FEATURE_ENABLED));
    return options;
}

static isoline_component_t* c_test_component(wasm_engine_t* engine,
                                             isoline_component_options_t const* options,
                                             char const* name)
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
            isoline_error_delete(isoline_component_new(engine, options, bytes, (size_t) size, &component));
    }
    free(bytes);
    fclose(file);
    return component;
}

/* What the standard stream callbacks collected. */
typedef struct c_test_output_t
{
    char bytes[256];
    size_t length;
    int finalized;
} c_test_output_t;

static void ISOLINE_CALL c_test_write(void* context,
                                      isoline_stdio_stream_t stream,
                                      uint8_t const* bytes,
                                      size_t length)
{
    c_test_output_t* output = (c_test_output_t*) context;
    if (stream == ISOLINE_STDIO_OUTPUT && output->length + length <= sizeof output->bytes)
    {
        memcpy(output->bytes + output->length, bytes, length);
        output->length += length;
    }
}

static void ISOLINE_CALL c_test_finalize(void* context)
{
    ((c_test_output_t*) context)->finalized = 1;
}

/* command-hello.wat in a WASI store of a host of the given options. */
typedef struct c_test_rig_t
{
    wasm_engine_t* engine;
    isoline_component_options_t* features;
    isoline_component_t* component;
    isoline_wasi_host_t* host;
    isoline_component_linker_t* linker;
    isoline_component_store_t* store;
    isoline_component_instance_t* instance;
    isoline_component_func_t* run;
} c_test_rig_t;

static c_test_rig_t c_test_rig(isoline_wasi_options_t const* options)
{
    c_test_rig_t rig = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
    static char const runPath[] = "wasi:cli/run@0.3.3#run";
    rig.engine = wasm_engine_new();
    rig.features = c_test_wasi_features();
    rig.component = c_test_component(rig.engine, rig.features, "command-hello");
    isoline_error_delete(isoline_wasi_host_new(options, &rig.host));
    isoline_error_delete(isoline_component_linker_new(rig.features, &rig.linker));
    if (rig.host != NULL && rig.linker != NULL)
        isoline_error_delete(isoline_wasi_host_define(rig.host, rig.linker));
    if (rig.host != NULL)
        isoline_error_delete(isoline_component_store_new_wasi(rig.engine, NULL, rig.host, NULL, &rig.store));
    if (rig.store != NULL && rig.component != NULL)
        isoline_error_delete(
            isoline_component_instantiate(rig.store, rig.component, rig.linker, &rig.instance));
    if (rig.instance != NULL)
        isoline_error_delete(
            isoline_component_instance_func(rig.instance, runPath, sizeof runPath - 1, &rig.run));
    return rig;
}

static void c_test_rig_delete(c_test_rig_t* rig)
{
    isoline_component_func_delete(rig->run);
    isoline_component_instance_delete(rig->instance);
    isoline_component_store_delete(rig->store);
    isoline_component_linker_delete(rig->linker);
    isoline_wasi_host_delete(rig->host);
    isoline_component_delete(rig->component);
    isoline_component_options_delete(rig->features);
    wasm_engine_delete(rig->engine);
}

/* Starts the rig's run. */
static isoline_call_t* c_test_start(c_test_rig_t const* rig)
{
    isoline_component_value_builder_t* builder = NULL;
    isoline_component_values_t* arguments = NULL;
    isoline_call_t* call = NULL;
    wasm_trap_t* trap = NULL;
    if (isoline_component_func_arguments(rig->run, &builder) != NULL)
        return NULL;
    isoline_error_delete(isoline_component_value_builder_finish(builder, &arguments));
    isoline_component_value_builder_delete(builder);
    isoline_error_delete(isoline_component_func_call_async(rig->run, arguments, &call, &trap));
    isoline_component_values_delete(arguments);
    wasm_trap_delete(trap);
    return call;
}

ISOLINE_TEST_CASE(stdoutCallbackReceivesBytes)
{
    c_test_output_t output = { { 0 }, 0, 0 };
    isoline_wasi_options_t* options = NULL;
    c_test_rig_t rig;
    isoline_call_t* call = NULL;
    isoline_run_outcome_t outcome = ISOLINE_RUN_IDLE;
    REQUIRE(isoline_wasi_options_new(&options) == NULL);
    REQUIRE(isoline_wasi_options_set_stdio_mode(options, ISOLINE_STDIO_OUTPUT, ISOLINE_STDIO_CALLBACK)
            == NULL);
    REQUIRE(isoline_wasi_options_set_stdio_callbacks(options, NULL, c_test_write, &output, c_test_finalize)
            == NULL);
    rig = c_test_rig(options);
    REQUIRE(rig.run != NULL);
    call = c_test_start(&rig);
    REQUIRE(call != NULL);
    CHECK(isoline_wasi_host_run_until(rig.host, rig.store, call, 10000000000u, &outcome) == NULL);
    CHECK(outcome == ISOLINE_RUN_DONE);
    CHECK(isoline_call_state(call) == ISOLINE_CALL_RETURNED);
    CHECK(output.length == 6 && memcmp(output.bytes, "hello\n", 6) == 0);
    isoline_call_delete(call);
    c_test_rig_delete(&rig);
    CHECK(!output.finalized);
    isoline_wasi_options_delete(options);
    CHECK(output.finalized);
}

ISOLINE_TEST_CASE(missingPreopenIsSetupError)
{
    static char const missing[] = "/isoline-c-wasi-test/no-such-directory";
    wasm_engine_t* engine = wasm_engine_new();
    isoline_wasi_grants_t* grants = NULL;
    isoline_wasi_host_t* host = NULL;
    isoline_component_store_t* store = NULL;
    REQUIRE(isoline_wasi_grants_new(&grants) == NULL);
    REQUIRE(isoline_wasi_grants_add_directory(
                grants, missing, sizeof missing - 1, "/data", 5, ISOLINE_DIRECTORY_READ_WRITE)
            == NULL);
    REQUIRE(isoline_wasi_host_new(NULL, &host) == NULL);
    CHECK(c_test_code_of(isoline_component_store_new_wasi(engine, NULL, host, grants, &store))
          == ISOLINE_ERROR_WASI_SETUP);
    CHECK(store == NULL);
    isoline_wasi_host_delete(host);
    isoline_wasi_grants_delete(grants);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(limitKeysChecked)
{
    isoline_wasi_options_t* options = NULL;
    REQUIRE(isoline_wasi_options_new(&options) == NULL);
    CHECK(isoline_wasi_options_set_limit(options, ISOLINE_WASI_LIMIT_READ_CHUNK, 4096) == NULL);
    CHECK(isoline_wasi_options_set_limit(options, ISOLINE_WASI_LIMIT_BLOCKING_THREADS, 4) == NULL);
    CHECK(c_test_code_of(isoline_wasi_options_set_limit(options, ISOLINE_WASI_LIMIT_BLOCKING_THREADS, 1))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_wasi_options_set_limit(options, ISOLINE_WASI_LIMIT_PREOPENS, UINT64_MAX))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_wasi_options_set_limit(options, 9999, 1)) == ISOLINE_ERROR_UNKNOWN_OPTION);
    CHECK(c_test_code_of(isoline_wasi_options_set_stdio_mode(options, 3, ISOLINE_STDIO_NULL))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    isoline_wasi_options_delete(options);
}

ISOLINE_TEST_CASE(storeRunUntilRefused)
{
    c_test_rig_t rig = c_test_rig(NULL);
    isoline_call_t* call = NULL;
    isoline_run_outcome_t outcome = ISOLINE_RUN_IDLE;
    REQUIRE(rig.run != NULL);
    call = c_test_start(&rig);
    REQUIRE(call != NULL);
    CHECK(c_test_code_of(isoline_component_store_run_until(rig.store, call, 0, &outcome))
          == ISOLINE_ERROR_WASI_SETUP);
    CHECK(isoline_wasi_host_run_until(rig.host, rig.store, call, 10000000000u, &outcome) == NULL);
    CHECK(outcome == ISOLINE_RUN_DONE);
    isoline_call_delete(call);
    c_test_rig_delete(&rig);
}

ISOLINE_TEST_CASE(nullArgumentsRefused)
{
    isoline_run_outcome_t outcome = ISOLINE_RUN_IDLE;
    CHECK(c_test_code_of(isoline_wasi_grants_new(NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_wasi_options_new(NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_wasi_host_new(NULL, NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_wasi_host_run_until(NULL, NULL, NULL, 0, &outcome))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_component_store_new_wasi(NULL, NULL, NULL, NULL, NULL))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    isoline_wasi_grants_delete(NULL);
    isoline_wasi_options_delete(NULL);
    isoline_wasi_host_delete(NULL);
    isoline_wasi_host_input_ready(NULL);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
