/* SPDX-License-Identifier: Apache-2.0 */
/*
 * isoline_wasi_run_command() from C (plan P17b Task 11): wasi:cli/command components run on a WASI host's
 * loop, their exit status any u8, a trap 134.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <isoline/c/isoline.h>

#define C_TEST_SUITE "wasi_command"
#define C_TEST_CASES(X) \
    X(helloPrints)      \
    X(exitCodeFromExit) \
    X(trapIs134)        \
    X(notACommand)      \
    X(olderOutcomeStructGetsPrefix)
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

/* The test component name in a WASI store of a host of the given options. */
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

static c_test_rig_t c_test_rig(isoline_wasi_options_t const* options, char const* name)
{
    c_test_rig_t rig = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
    static char const runPath[] = "wasi:cli/run@0.3.2#run";
    rig.engine = wasm_engine_new();
    rig.features = c_test_wasi_features();
    rig.component = c_test_component(rig.engine, rig.features, name);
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

/* Runs the rig's command; its outcome in *outcome, its trap in *trap. */
static isoline_error_code_t c_test_run(c_test_rig_t const* rig,
                                       isoline_command_outcome_t* outcome,
                                       wasm_trap_t** trap)
{
    return c_test_code_of(
        isoline_wasi_run_command(rig->host, rig->store, rig->instance, 10000000000u, outcome, trap));
}

/* Options whose standard output is the test's callback. */
static isoline_wasi_options_t* c_test_options(c_test_output_t* output)
{
    isoline_wasi_options_t* options = NULL;
    isoline_error_delete(isoline_wasi_options_new(&options));
    if (options != NULL)
    {
        isoline_error_delete(
            isoline_wasi_options_set_stdio_mode(options, ISOLINE_STDIO_OUTPUT, ISOLINE_STDIO_CALLBACK));
        isoline_error_delete(
            isoline_wasi_options_set_stdio_callbacks(options, NULL, c_test_write, output, c_test_finalize));
    }
    return options;
}

ISOLINE_TEST_CASE(helloPrints)
{
    c_test_output_t output = { { 0 }, 0, 0 };
    isoline_wasi_options_t* options = c_test_options(&output);
    c_test_rig_t rig = c_test_rig(options, "command-hello");
    isoline_command_outcome_t outcome;
    wasm_trap_t* trap = NULL;
    memset(&outcome, 0, sizeof outcome);
    outcome.struct_size = sizeof outcome;
    REQUIRE(rig.instance != NULL);
    CHECK(c_test_run(&rig, &outcome, &trap) == 0);
    CHECK(outcome.end == ISOLINE_COMMAND_RETURNED);
    CHECK(outcome.exit_code == 0);
    CHECK(trap == NULL);
    CHECK(output.length == 6 && memcmp(output.bytes, "hello\n", 6) == 0);
    c_test_rig_delete(&rig);
    isoline_wasi_options_delete(options);
    CHECK(output.finalized);
}

ISOLINE_TEST_CASE(exitCodeFromExit)
{
    c_test_rig_t rig = c_test_rig(NULL, "command-exit");
    isoline_command_outcome_t outcome;
    wasm_trap_t* trap = NULL;
    memset(&outcome, 0, sizeof outcome);
    outcome.struct_size = sizeof outcome;
    REQUIRE(rig.instance != NULL);
    CHECK(c_test_run(&rig, &outcome, &trap) == 0);
    CHECK(outcome.end == ISOLINE_COMMAND_EXIT_REQUESTED);
    CHECK(outcome.exit_code == 7);
    CHECK(trap == NULL);
    c_test_rig_delete(&rig);
}

ISOLINE_TEST_CASE(trapIs134)
{
    c_test_rig_t rig = c_test_rig(NULL, "command-trap");
    isoline_command_outcome_t outcome;
    wasm_trap_t* trap = NULL;
    memset(&outcome, 0, sizeof outcome);
    outcome.struct_size = sizeof outcome;
    REQUIRE(rig.instance != NULL);
    CHECK(c_test_run(&rig, &outcome, &trap) == 0);
    CHECK(outcome.end == ISOLINE_COMMAND_TRAPPED);
    CHECK(outcome.exit_code == 134);
    REQUIRE(trap != NULL);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_TRAP);
    wasm_trap_delete(trap);
    c_test_rig_delete(&rig);
}

ISOLINE_TEST_CASE(notACommand)
{
    c_test_rig_t rig = c_test_rig(NULL, "hello");
    isoline_command_outcome_t outcome;
    wasm_trap_t* trap = NULL;
    memset(&outcome, 0, sizeof outcome);
    outcome.struct_size = sizeof outcome;
    REQUIRE(rig.instance != NULL);
    CHECK(c_test_run(&rig, &outcome, &trap) == ISOLINE_ERROR_NOT_A_COMMAND);
    CHECK(trap == NULL);
    c_test_rig_delete(&rig);
}

ISOLINE_TEST_CASE(olderOutcomeStructGetsPrefix)
{
    c_test_rig_t rig = c_test_rig(NULL, "command-exit");
    isoline_command_outcome_t outcome;
    wasm_trap_t* trap = NULL;
    memset(&outcome, 0xAA, sizeof outcome);
    outcome.struct_size = offsetof(isoline_command_outcome_t, exit_code);
    REQUIRE(rig.instance != NULL);
    CHECK(c_test_run(&rig, &outcome, &trap) == 0);
    CHECK(outcome.end == ISOLINE_COMMAND_EXIT_REQUESTED);
    CHECK(outcome.exit_code == 0xAA);
    c_test_rig_delete(&rig);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
