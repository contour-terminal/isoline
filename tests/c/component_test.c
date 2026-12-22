/* SPDX-License-Identifier: Apache-2.0 */
/* Components as a C program sees them, through the shared library (plan P17b, Task 1): imports and exports
 * described in definition order, a malformed component's code, an index past the end refused, an unknown
 * option key refused, a size past the component byte cap refused before a byte is read, and one component
 * read by several threads at once.
 *
 * The components are tests/c/data/components/<name>.wat, compiled at build time into ISOLINE_C_COMPONENT_DIR.
 * Labelled memory and run under the build's cap (tests/c/CMakeLists.txt): it gives a size of 3 GiB over a
 * buffer of one byte. */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ThreadShim.h"
#include <isoline/c/component.h>
#include <isoline/c/isoline.h>

#define C_TEST_SUITE "component"
#define C_TEST_CASES(X)                                                                            \
    X(loadDescribesExports)                                                                        \
    X(importsDescribed)                                                                            \
    X(decodeErrorIsComponentDecode)                                                                \
    X(indexPastEndRefused) X(unknownOptionKeyRefused) X(hostileSizeRefused) X(sharedAcrossThreads) \
        X(nullArgumentsRefused)
#include "IsolineCTest.h"

#if !defined(ISOLINE_C_COMPONENT_DIR)
    #error "ISOLINE_C_COMPONENT_DIR names the directory of the compiled test components"
#endif

/* The bytes of a file. */
typedef struct c_test_bytes_t
{
    uint8_t* data;
    size_t size;
} c_test_bytes_t;

/* The compiled component @p name (without .wasm); empty when it cannot be read. */
static c_test_bytes_t c_test_component_bytes(char const* name)
{
    c_test_bytes_t bytes = { NULL, 0 };
    char path[1024];
    FILE* file = NULL;
    long size = 0;
    snprintf(path, sizeof path, "%s/%s.wasm", ISOLINE_C_COMPONENT_DIR, name);
    file = fopen(path, "rb");
    if (file == NULL)
        return bytes;
    if (fseek(file, 0, SEEK_END) == 0 && (size = ftell(file)) > 0 && fseek(file, 0, SEEK_SET) == 0)
    {
        bytes.data = (uint8_t*) malloc((size_t) size);
        if (bytes.data != NULL && fread(bytes.data, 1, (size_t) size, file) == (size_t) size)
            bytes.size = (size_t) size;
    }
    fclose(file);
    return bytes;
}

/* The code of @p error, which it deletes; 0 for none. */
static isoline_error_code_t c_test_code_of(isoline_error_t* error)
{
    isoline_error_code_t const code = error == NULL ? 0 : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/* Whether the name @p name of @p length bytes is @p expected. */
static int c_test_name_is(char const* name, size_t length, char const* expected)
{
    return length == strlen(expected) && memcmp(name, expected, length) == 0;
}

/* The component @p name loaded with the default options on @p engine; NULL when it does not load. */
static isoline_component_t* c_test_load(wasm_engine_t* engine, char const* name)
{
    isoline_component_t* component = NULL;
    c_test_bytes_t bytes = c_test_component_bytes(name);
    if (bytes.size != 0 && isoline_component_new(engine, NULL, bytes.data, bytes.size, &component) != NULL)
        component = NULL;
    free(bytes.data);
    return component;
}

ISOLINE_TEST_CASE(loadDescribesExports)
{
    wasm_engine_t* const engine = wasm_engine_new();
    isoline_component_t* const component = c_test_load(engine, "hello");
    char const* name = NULL;
    size_t length = 0;
    uint8_t hash[32] = { 0 };
    uint8_t const zero[32] = { 0 };
    REQUIRE(component != NULL);
    CHECK(isoline_component_import_count(component) == 0);
    REQUIRE(isoline_component_export_count(component) == 1);
    CHECK(isoline_component_export_name(component, 0, &name, &length) == NULL);
    CHECK(c_test_name_is(name, length, "hello"));
    isoline_component_hash(component, hash);
    CHECK(memcmp(hash, zero, sizeof hash) != 0);
    isoline_component_delete(component);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(importsDescribed)
{
    wasm_engine_t* const engine = wasm_engine_new();
    isoline_component_t* const component = c_test_load(engine, "two-exports");
    char const* name = NULL;
    size_t length = 0;
    REQUIRE(component != NULL);
    REQUIRE(isoline_component_import_count(component) == 1);
    CHECK(isoline_component_import_name(component, 0, &name, &length) == NULL);
    CHECK(c_test_name_is(name, length, "host-add"));
    REQUIRE(isoline_component_export_count(component) == 2);
    CHECK(isoline_component_export_name(component, 0, &name, &length) == NULL);
    CHECK(c_test_name_is(name, length, "first"));
    CHECK(isoline_component_export_name(component, 1, &name, &length) == NULL);
    CHECK(c_test_name_is(name, length, "second"));
    isoline_component_delete(component);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(decodeErrorIsComponentDecode)
{
    /* A component's preamble with a section of an unknown id. */
    static uint8_t const malformed[] = { 0x00, 0x61, 0x73, 0x6d, 0x0d, 0x00, 0x01, 0x00, 0x7f, 0x00 };
    wasm_engine_t* const engine = wasm_engine_new();
    isoline_component_t* component = NULL;
    isoline_error_t* const error =
        isoline_component_new(engine, NULL, malformed, sizeof malformed, &component);
    REQUIRE(error != NULL);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_COMPONENT_DECODE);
    CHECK(isoline_error_code(error) == 36);
    CHECK(strlen(isoline_error_message(error)) != 0);
    CHECK(component == NULL);
    isoline_error_delete(error);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(indexPastEndRefused)
{
    wasm_engine_t* const engine = wasm_engine_new();
    isoline_component_t* const component = c_test_load(engine, "hello");
    char const* name = "untouched";
    size_t length = 7;
    REQUIRE(component != NULL);
    CHECK(c_test_code_of(isoline_component_export_name(component, 1, &name, &length))
          == ISOLINE_ERROR_OUT_OF_BOUNDS);
    CHECK(c_test_code_of(isoline_component_import_name(component, 0, &name, &length))
          == ISOLINE_ERROR_OUT_OF_BOUNDS);
    CHECK(c_test_code_of(isoline_component_export_name(component, SIZE_MAX, &name, &length))
          == ISOLINE_ERROR_OUT_OF_BOUNDS);
    CHECK(strcmp(name, "untouched") == 0 && length == 7);
    isoline_component_delete(component);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(unknownOptionKeyRefused)
{
    isoline_component_options_t* options = NULL;
    REQUIRE(isoline_component_options_new(&options) == NULL);
    CHECK(c_test_code_of(isoline_component_options_set_feature(options, 0, ISOLINE_FEATURE_ENABLED))
          == ISOLINE_ERROR_UNKNOWN_OPTION);
    CHECK(c_test_code_of(isoline_component_options_set_feature(options, 1000, ISOLINE_FEATURE_ENABLED))
          == ISOLINE_ERROR_UNKNOWN_OPTION);
    CHECK(c_test_code_of(isoline_component_options_set_limit(options, 0, 1)) == ISOLINE_ERROR_UNKNOWN_OPTION);
    CHECK(c_test_code_of(isoline_component_options_set_limit(options, 1000, 1))
          == ISOLINE_ERROR_UNKNOWN_OPTION);
    CHECK(c_test_code_of(isoline_component_options_set_limit(options, ISOLINE_COMPONENT_LIMIT_TYPE_DEPTH, 50))
          == 0);
    CHECK(c_test_code_of(isoline_component_options_set_cache(options, NULL)) == 0);
    isoline_component_options_delete(options);
}

ISOLINE_TEST_CASE(hostileSizeRefused)
{
    /* 3 GiB claimed over one byte: past the component byte cap, refused before a byte is read. */
    static uint8_t const one[1] = { 0 };
    size_t const claimed = (size_t) 3 << 30U;
    wasm_engine_t* const engine = wasm_engine_new();
    isoline_component_t* component = NULL;
    isoline_error_t* const error =
        isoline_component_new(engine, NULL, one, sizeof(size_t) > 4 ? claimed : SIZE_MAX, &component);
    REQUIRE(error != NULL);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_COMPONENT_DECODE);
    CHECK(component == NULL);
    isoline_error_delete(error);
    wasm_engine_delete(engine);
}

/* What one reader thread checks. */
typedef struct c_test_reader_t
{
    isoline_component_t const* component;
    size_t mismatches;
} c_test_reader_t;

static void c_test_read_component(void* context)
{
    c_test_reader_t* const reader = (c_test_reader_t*) context;
    int round = 0;
    for (round = 0; round < 1000; ++round)
    {
        char const* name = NULL;
        size_t length = 0;
        isoline_error_t* const error = isoline_component_export_name(reader->component, 1, &name, &length);
        if (error != NULL || !c_test_name_is(name, length, "second")
            || isoline_component_export_count(reader->component) != 2)
            ++reader->mismatches;
        isoline_error_delete(error);
    }
}

ISOLINE_TEST_CASE(sharedAcrossThreads)
{
    enum
    {
        Readers = 8
    };
    wasm_engine_t* const engine = wasm_engine_new();
    isoline_component_t* const component = c_test_load(engine, "two-exports");
    c_test_thread_t threads[Readers];
    c_test_reader_t readers[Readers];
    int index = 0;
    REQUIRE(component != NULL);
    for (index = 0; index < Readers; ++index)
    {
        readers[index].component = component;
        readers[index].mismatches = 0;
        REQUIRE(c_test_thread_start(&threads[index], c_test_read_component, &readers[index]) == 0);
    }
    for (index = 0; index < Readers; ++index)
    {
        c_test_thread_join(&threads[index]);
        CHECK(readers[index].mismatches == 0);
    }
    isoline_component_delete(component);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(nullArgumentsRefused)
{
    wasm_engine_t* const engine = wasm_engine_new();
    isoline_component_t* component = NULL;
    char const* name = NULL;
    size_t length = 0;
    static uint8_t const one[1] = { 0 };
    CHECK(c_test_code_of(isoline_component_options_new(NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_component_new(NULL, NULL, one, 1, &component))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_component_new(engine, NULL, NULL, 1, &component))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_component_new(engine, NULL, one, 1, NULL))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_component_export_name(NULL, 0, &name, &length))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(isoline_component_import_count(NULL) == 0);
    CHECK(isoline_component_export_count(NULL) == 0);
    isoline_component_delete(NULL);
    isoline_component_options_delete(NULL);
    wasm_engine_delete(engine);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
