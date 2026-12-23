/* SPDX-License-Identifier: Apache-2.0 */
/* Component stores, instances and synchronous calls as a C program sees them (plan P17b, Task 3): a string
 * result, every kind of value through an echo, a trap that locks the store down, an interrupt before the
 * call, an import nothing satisfies named, a builder of another function refused, handles of a deleted store
 * refused, and an async export whose loop cannot progress trapping "deadlock detected".
 *
 * The components are tests/c/data/components/<name>.wat, compiled at build time into ISOLINE_C_COMPONENT_DIR.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <isoline/c/isoline.h>

#define C_TEST_SUITE "component_call"
#define C_TEST_CASES(X)                                                               \
    X(helloReturnsString)                                                             \
    X(echoScalarAndString)                                                            \
    X(roundTripEveryKind)                                                             \
    X(trapLocksDown)                                                                  \
    X(interruptBeforeCall)                                                            \
    X(unsatisfiedImportNamed)                                                         \
    X(foreignBuilderRefused) X(handleAfterStoreDeleteRefused) X(asyncExportDeadlocks) \
        X(nullArgumentsRefused)
#include "IsolineCTest.h"

#if !defined(ISOLINE_C_COMPONENT_DIR)
    #error "ISOLINE_C_COMPONENT_DIR names the directory of the compiled test components"
#endif

/* A store with one instance of a component, and what made it. */
typedef struct c_test_rig_t
{
    wasm_engine_t* engine;
    isoline_component_t* component;
    isoline_component_linker_t* linker;
    isoline_component_store_t* store;
    isoline_component_instance_t* instance;
} c_test_rig_t;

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

/* A rig of @p name: its instance is NULL when it does not instantiate. */
static c_test_rig_t c_test_rig(char const* name)
{
    c_test_rig_t rig = { NULL, NULL, NULL, NULL, NULL };
    rig.engine = wasm_engine_new();
    rig.component = c_test_component(rig.engine, name);
    isoline_error_delete(isoline_component_linker_new(NULL, &rig.linker));
    isoline_error_delete(isoline_component_store_new(rig.engine, NULL, &rig.store));
    if (rig.component != NULL)
        isoline_error_delete(
            isoline_component_instantiate(rig.store, rig.component, rig.linker, &rig.instance));
    return rig;
}

static void c_test_rig_delete(c_test_rig_t* rig)
{
    isoline_component_instance_delete(rig->instance);
    isoline_component_store_delete(rig->store);
    isoline_component_linker_delete(rig->linker);
    isoline_component_delete(rig->component);
    wasm_engine_delete(rig->engine);
}

/* The function @p path of @p rig's instance; NULL when it has none. */
static isoline_component_func_t* c_test_func(c_test_rig_t const* rig, char const* path)
{
    isoline_component_func_t* func = NULL;
    isoline_error_delete(isoline_component_instance_func(rig->instance, path, strlen(path), &func));
    return func;
}

/* Root 0 of @p values. */
static isoline_component_value_t c_test_root(isoline_component_values_t const* values)
{
    isoline_component_value_t root = { 0, 0 };
    isoline_error_delete(isoline_component_values_root(values, 0, &root));
    return root;
}

/* Whether the string @p value of @p values is @p expected. */
static int c_test_text_is(isoline_component_values_t const* values,
                          isoline_component_value_t value,
                          char const* expected)
{
    wasm_byte_vec_t text = { 0, NULL };
    int same = 0;
    if (isoline_component_value_string_utf8(values, value, &text) == NULL)
        same =
            text.size == strlen(expected) && (text.size == 0 || memcmp(text.data, expected, text.size) == 0);
    wasm_byte_vec_delete(&text);
    return same;
}

/* Calls @p func with no arguments; the results, NULL when it trapped (the trap in @p outTrap). */
static isoline_component_values_t* c_test_call0(isoline_component_func_t const* func, wasm_trap_t** outTrap)
{
    isoline_component_value_builder_t* builder = NULL;
    isoline_component_values_t* arguments = NULL;
    isoline_component_values_t* results = NULL;
    isoline_error_delete(isoline_component_func_arguments(func, &builder));
    isoline_error_delete(isoline_component_value_builder_finish(builder, &arguments));
    isoline_error_delete(isoline_component_func_call(func, arguments, &results, outTrap));
    isoline_component_values_delete(arguments);
    isoline_component_value_builder_delete(builder);
    return results;
}

ISOLINE_TEST_CASE(helloReturnsString)
{
    c_test_rig_t rig = c_test_rig("hello");
    isoline_component_func_t* func = NULL;
    isoline_component_values_t* results = NULL;
    wasm_trap_t* trap = NULL;
    REQUIRE(rig.instance != NULL);
    func = c_test_func(&rig, "hello");
    REQUIRE(func != NULL);
    results = c_test_call0(func, &trap);
    REQUIRE(results != NULL);
    CHECK(trap == NULL);
    CHECK(isoline_component_values_count(results) == 1);
    CHECK(isoline_component_value_kind(results, c_test_root(results)) == ISOLINE_COMPONENT_KIND_STRING);
    CHECK(c_test_text_is(results, c_test_root(results), "Hello, World!"));
    CHECK(isoline_component_store_lockdown_state(rig.store) == ISOLINE_STORE_LIVE);
    isoline_component_values_delete(results);
    isoline_component_func_delete(func);
    c_test_rig_delete(&rig);
}

ISOLINE_TEST_CASE(echoScalarAndString)
{
    c_test_rig_t rig = c_test_rig("echo");
    isoline_component_func_t* numbers = NULL;
    isoline_component_func_t* strings = NULL;
    isoline_component_value_builder_t* builder = NULL;
    isoline_component_values_t* arguments = NULL;
    isoline_component_values_t* results = NULL;
    wasm_trap_t* trap = NULL;
    REQUIRE(rig.instance != NULL);
    numbers = c_test_func(&rig, "echo-u64");
    strings = c_test_func(&rig, "echo-string");
    REQUIRE(numbers != NULL && strings != NULL);
    CHECK(isoline_component_func_arguments(numbers, &builder) == NULL);
    CHECK(isoline_component_value_builder_scalar(builder, UINT64_C(0xFEDCBA9876543210)) == NULL);
    CHECK(isoline_component_value_builder_finish(builder, &arguments) == NULL);
    CHECK(isoline_component_func_call(numbers, arguments, &results, &trap) == NULL);
    REQUIRE(results != NULL);
    CHECK(isoline_component_value_scalar_bits(results, c_test_root(results)) == UINT64_C(0xFEDCBA9876543210));
    isoline_component_values_delete(results);
    isoline_component_values_delete(arguments);
    isoline_component_value_builder_delete(builder);
    builder = NULL;
    CHECK(isoline_component_func_arguments(strings, &builder) == NULL);
    CHECK(isoline_component_value_builder_string(builder, "h\xC3\xA9llo", 6) == NULL);
    CHECK(isoline_component_value_builder_finish(builder, &arguments) == NULL);
    results = NULL;
    CHECK(isoline_component_func_call(strings, arguments, &results, &trap) == NULL);
    REQUIRE(results != NULL);
    CHECK(c_test_text_is(results, c_test_root(results), "h\xC3\xA9llo"));
    isoline_component_values_delete(results);
    isoline_component_values_delete(arguments);
    isoline_component_value_builder_delete(builder);
    isoline_component_func_delete(numbers);
    isoline_component_func_delete(strings);
    c_test_rig_delete(&rig);
}

/* Builds echo.wat's record of every kind. */
static int c_test_build_kinds(isoline_component_value_builder_t* builder)
{
    static uint64_t const scalars[] = { 1,
                                        0xFF,
                                        200,
                                        0x8000,
                                        65535,
                                        0xFFFFFFFE,
                                        4000000000u,
                                        UINT64_C(0x8000000000000000),
                                        UINT64_MAX,
                                        0x3F800000,
                                        UINT64_C(0x3FF0000000000000),
                                        0x1F600 };
    size_t index = 0;
    int failed = isoline_component_value_builder_begin(builder, 21) != NULL;
    for (index = 0; index < sizeof scalars / sizeof scalars[0]; ++index)
        failed |= isoline_component_value_builder_scalar(builder, scalars[index]) != NULL;
    failed |= isoline_component_value_builder_string(builder, "text", 4) != NULL;
    failed |= isoline_component_value_builder_begin(builder, 3) != NULL; /* bytes */
    for (index = 0; index < 3; ++index)
        failed |= isoline_component_value_builder_scalar(builder, 10 + index) != NULL;
    failed |= isoline_component_value_builder_end(builder) != NULL;
    failed |= isoline_component_value_builder_begin(builder, 2) != NULL; /* words */
    failed |= isoline_component_value_builder_string(builder, "one", 3) != NULL;
    failed |= isoline_component_value_builder_string(builder, "two", 3) != NULL;
    failed |= isoline_component_value_builder_end(builder) != NULL;
    failed |= isoline_component_value_builder_begin(builder, 2) != NULL; /* pair */
    failed |= isoline_component_value_builder_scalar(builder, 7) != NULL;
    failed |= isoline_component_value_builder_string(builder, "seven", 5) != NULL;
    failed |= isoline_component_value_builder_end(builder) != NULL;
    failed |= isoline_component_value_builder_begin(builder, 2) != NULL; /* choice: name */
    failed |= isoline_component_value_builder_string(builder, "named", 5) != NULL;
    failed |= isoline_component_value_builder_end(builder) != NULL;
    failed |= isoline_component_value_builder_scalar(builder, 2) != NULL; /* colour: blue */
    failed |= isoline_component_value_builder_begin(builder, 1) != NULL;  /* maybe: some */
    failed |= isoline_component_value_builder_scalar(builder, 99) != NULL;
    failed |= isoline_component_value_builder_end(builder) != NULL;
    failed |= isoline_component_value_builder_begin(builder, 1) != NULL; /* outcome: error */
    failed |= isoline_component_value_builder_string(builder, "bad", 3) != NULL;
    failed |= isoline_component_value_builder_end(builder) != NULL;
    failed |= isoline_component_value_builder_scalar(builder, 5) != NULL; /* perms: r, x */
    failed |= isoline_component_value_builder_end(builder) != NULL;
    return !failed;
}

ISOLINE_TEST_CASE(roundTripEveryKind)
{
    c_test_rig_t rig = c_test_rig("echo");
    isoline_component_func_t* func = NULL;
    isoline_component_value_builder_t* builder = NULL;
    isoline_component_values_t* arguments = NULL;
    isoline_component_values_t* results = NULL;
    isoline_component_value_t record = { 0, 0 };
    isoline_component_value_t field = { 0, 0 };
    isoline_component_value_t fields[21];
    isoline_component_value_t child = { 0, 0 };
    wasm_trap_t* trap = NULL;
    size_t count = 0;
    REQUIRE(rig.instance != NULL);
    func = c_test_func(&rig, "echo-kinds");
    REQUIRE(func != NULL);
    CHECK(isoline_component_func_arguments(func, &builder) == NULL);
    REQUIRE(c_test_build_kinds(builder));
    CHECK(isoline_component_value_builder_finish(builder, &arguments) == NULL);
    CHECK(isoline_component_func_call(func, arguments, &results, &trap) == NULL);
    REQUIRE(results != NULL);
    record = c_test_root(results);
    CHECK(isoline_component_value_kind(results, record) == ISOLINE_COMPONENT_KIND_RECORD);
    for (int has = isoline_component_value_first_child(results, record, &field); has && count < 21;
         has = isoline_component_value_next_sibling(results, record, field, &field))
        fields[count++] = field;
    REQUIRE(count == 21);
    CHECK(isoline_component_value_scalar_bits(results, fields[0]) == 1);
    CHECK(isoline_component_value_scalar_bits(results, fields[7]) == UINT64_C(0x8000000000000000));
    CHECK(isoline_component_value_scalar_bits(results, fields[10]) == UINT64_C(0x3FF0000000000000));
    CHECK(isoline_component_value_scalar_bits(results, fields[11]) == 0x1F600);
    CHECK(c_test_text_is(results, fields[12], "text"));
    CHECK(isoline_component_value_child_count(results, fields[13]) == 3);
    REQUIRE(isoline_component_value_first_child(results, fields[14], &child));
    REQUIRE(isoline_component_value_next_sibling(results, fields[14], child, &child));
    CHECK(c_test_text_is(results, child, "two"));
    CHECK(isoline_component_value_kind(results, fields[15]) == ISOLINE_COMPONENT_KIND_TUPLE);
    CHECK(isoline_component_value_case_index(results, fields[16]) == 2);
    REQUIRE(isoline_component_value_first_child(results, fields[16], &child));
    CHECK(c_test_text_is(results, child, "named"));
    CHECK(isoline_component_value_case_index(results, fields[17]) == 2);
    CHECK(isoline_component_value_kind(results, fields[18]) == ISOLINE_COMPONENT_KIND_OPTION);
    CHECK(isoline_component_value_case_index(results, fields[19]) == 1);
    CHECK(isoline_component_value_flag_bits(results, fields[20]) == 5);
    isoline_component_values_delete(results);
    isoline_component_values_delete(arguments);
    isoline_component_value_builder_delete(builder);
    isoline_component_func_delete(func);
    c_test_rig_delete(&rig);
}

ISOLINE_TEST_CASE(trapLocksDown)
{
    c_test_rig_t rig = c_test_rig("echo");
    isoline_component_func_t* func = NULL;
    wasm_trap_t* trap = NULL;
    isoline_component_values_t* results = NULL;
    REQUIRE(rig.instance != NULL);
    func = c_test_func(&rig, "trap");
    REQUIRE(func != NULL);
    results = c_test_call0(func, &trap);
    CHECK(results == NULL);
    REQUIRE(trap != NULL);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_TRAP);
    wasm_trap_delete(trap);
    CHECK(isoline_component_store_lockdown_state(rig.store) == ISOLINE_STORE_LOCKED_DOWN);
    /* A locked-down store refuses the next call with no guest entry. */
    trap = NULL;
    results = c_test_call0(func, &trap);
    CHECK(results == NULL);
    REQUIRE(trap != NULL);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_LOCKED_DOWN);
    wasm_trap_delete(trap);
    isoline_component_func_delete(func);
    c_test_rig_delete(&rig);
}

ISOLINE_TEST_CASE(interruptBeforeCall)
{
    c_test_rig_t rig = c_test_rig("hello");
    isoline_component_func_t* func = NULL;
    isoline_interrupt_handle_t* handle = NULL;
    wasm_trap_t* trap = NULL;
    REQUIRE(rig.instance != NULL);
    func = c_test_func(&rig, "hello");
    handle = isoline_component_store_interrupt_handle(rig.store);
    REQUIRE(func != NULL && handle != NULL);
    isoline_interrupt_handle_interrupt(handle);
    CHECK(c_test_call0(func, &trap) == NULL);
    REQUIRE(trap != NULL);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_INTERRUPTED);
    CHECK(isoline_component_store_lockdown_state(rig.store) == ISOLINE_STORE_LOCKED_DOWN);
    wasm_trap_delete(trap);
    isoline_component_func_delete(func);
    c_test_rig_delete(&rig);
    /* The handle outlives the store. */
    isoline_interrupt_handle_interrupt(handle);
    isoline_interrupt_handle_delete(handle);
}

ISOLINE_TEST_CASE(unsatisfiedImportNamed)
{
    c_test_rig_t rig = c_test_rig("two-exports");
    isoline_component_instance_t* instance = NULL;
    isoline_error_t* error = NULL;
    REQUIRE(rig.component != NULL && rig.instance == NULL);
    error = isoline_component_instantiate(rig.store, rig.component, rig.linker, &instance);
    REQUIRE(error != NULL);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_UNSATISFIED_IMPORT);
    CHECK(isoline_error_code(error) == 39);
    CHECK(strstr(isoline_error_message(error), "host-add") != NULL);
    CHECK(instance == NULL);
    CHECK(isoline_component_store_lockdown_state(rig.store) == ISOLINE_STORE_LIVE);
    isoline_error_delete(error);
    c_test_rig_delete(&rig);
}

ISOLINE_TEST_CASE(foreignBuilderRefused)
{
    c_test_rig_t rig = c_test_rig("echo");
    isoline_component_func_t* numbers = NULL;
    isoline_component_func_t* strings = NULL;
    isoline_component_value_builder_t* builder = NULL;
    isoline_component_values_t* arguments = NULL;
    isoline_component_values_t* results = NULL;
    wasm_trap_t* trap = NULL;
    REQUIRE(rig.instance != NULL);
    numbers = c_test_func(&rig, "echo-u64");
    strings = c_test_func(&rig, "echo-string");
    REQUIRE(numbers != NULL && strings != NULL);
    CHECK(isoline_component_func_arguments(numbers, &builder) == NULL);
    CHECK(isoline_component_value_builder_scalar(builder, 1) == NULL);
    CHECK(isoline_component_value_builder_finish(builder, &arguments) == NULL);
    CHECK(c_test_code_of(isoline_component_func_call(strings, arguments, &results, &trap))
          == ISOLINE_ERROR_VALUE_TYPE_MISMATCH);
    CHECK(results == NULL && trap == NULL);
    CHECK(isoline_component_store_lockdown_state(rig.store) == ISOLINE_STORE_LIVE);
    isoline_component_values_delete(arguments);
    isoline_component_value_builder_delete(builder);
    isoline_component_func_delete(numbers);
    isoline_component_func_delete(strings);
    c_test_rig_delete(&rig);
}

ISOLINE_TEST_CASE(handleAfterStoreDeleteRefused)
{
    c_test_rig_t rig = c_test_rig("hello");
    isoline_component_func_t* func = NULL;
    isoline_component_func_t* again = NULL;
    isoline_component_value_builder_t* builder = NULL;
    isoline_component_values_t* results = NULL;
    REQUIRE(rig.instance != NULL);
    func = c_test_func(&rig, "hello");
    REQUIRE(func != NULL);
    isoline_component_store_delete(rig.store);
    rig.store = NULL;
    CHECK(c_test_code_of(isoline_component_func_arguments(func, &builder)) == ISOLINE_ERROR_STORE_DELETED);
    CHECK(builder == NULL);
    CHECK(c_test_code_of(isoline_component_instance_func(rig.instance, "hello", 5, &again))
          == ISOLINE_ERROR_STORE_DELETED);
    CHECK(c_test_code_of(isoline_component_func_call(func, NULL, &results, NULL)) != 0);
    CHECK(results == NULL);
    isoline_component_func_delete(func);
    c_test_rig_delete(&rig);
}

ISOLINE_TEST_CASE(asyncExportDeadlocks)
{
    c_test_rig_t rig = c_test_rig("deadlock");
    isoline_component_func_t* func = NULL;
    wasm_trap_t* trap = NULL;
    wasm_message_t message = { 0, NULL };
    REQUIRE(rig.instance != NULL);
    func = c_test_func(&rig, "f");
    REQUIRE(func != NULL);
    CHECK(c_test_call0(func, &trap) == NULL);
    REQUIRE(trap != NULL);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_TRAP);
    wasm_trap_message(trap, &message);
    CHECK(message.data != NULL && strstr(message.data, "deadlock detected") != NULL);
    wasm_byte_vec_delete(&message);
    CHECK(isoline_component_store_lockdown_state(rig.store) == ISOLINE_STORE_LOCKED_DOWN);
    wasm_trap_delete(trap);
    isoline_component_func_delete(func);
    c_test_rig_delete(&rig);
}

ISOLINE_TEST_CASE(nullArgumentsRefused)
{
    isoline_component_linker_t* linker = NULL;
    isoline_component_store_t* store = NULL;
    isoline_component_store_options_t* options = NULL;
    CHECK(c_test_code_of(isoline_component_linker_new(NULL, NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_component_store_new(NULL, NULL, &store)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_component_linker_define_module(linker, "m", 1, NULL))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_component_func_call(NULL, NULL, NULL, NULL))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(isoline_component_store_lockdown_state(NULL) == ISOLINE_STORE_LOCKED_DOWN);
    CHECK(isoline_component_store_interrupt_handle(NULL) == NULL);
    /* Caps that refuse every thread refuse the store. */
    REQUIRE(isoline_component_store_options_new(&options) == NULL);
    CHECK(isoline_component_store_options_set_limit(options, ISOLINE_COMPONENT_LIMIT_THREADS, 0) == NULL);
    {
        wasm_engine_t* const engine = wasm_engine_new();
        CHECK(c_test_code_of(isoline_component_store_new(engine, options, &store))
              == ISOLINE_ERROR_INVALID_ARGUMENT);
        CHECK(store == NULL);
        wasm_engine_delete(engine);
    }
    isoline_component_store_options_delete(options);
    isoline_component_store_delete(NULL);
    isoline_component_instance_delete(NULL);
    isoline_component_func_delete(NULL);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
