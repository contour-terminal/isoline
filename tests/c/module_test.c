/* SPDX-License-Identifier: Apache-2.0 */
/* Modules as a C program sees them, through the shared library: a size past the engine's module byte limit
 * refused before a byte is read, a malformed module's message, the proposal a refused module needs, imports
 * and exports described truthfully, a module shared between stores of one engine identity and refused by one
 * of another, and host info of each module object's own.
 *
 * Labelled memory and run under the build's cap (tests/c/CMakeLists.txt): it gives a size of 3 GiB over a
 * buffer of one byte. */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <isoline/c/isoline.h>

#define C_TEST_SUITE "module"
#define C_TEST_LOAD_CASES(X)       \
    X(tooLargeRefusedBeforeDecode) \
    X(decodeErrorMessage) X(disabledFeatureNamed) X(validateReportsWithoutKeeping)
#define C_TEST_DESCRIBE_CASES(X) X(importsDescribeTruthfully) X(wasmHModuleOfAStore)
#define C_TEST_SHARE_CASES(X) \
    X(obtainAcrossEngineIdentityRefused) X(sharedAcrossStores) X(hostInfoIsPerObject) X(nullArgumentsRefused)
#define C_TEST_CASES(X) C_TEST_LOAD_CASES(X) C_TEST_DESCRIBE_CASES(X) C_TEST_SHARE_CASES(X)
#include "IsolineCTest.h"

/* The empty module. */
static uint8_t const c_test_empty[] = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };

/* (module (type (func (param i32))) (import "env" "f" (func (type 0))) (import "env" "m" (memory 1))
 *         (export "mem" (memory 0))) */
static uint8_t const c_test_imports[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,                   /* header */
    0x01, 0x05, 0x01, 0x60, 0x01, 0x7f, 0x00,                         /* type */
    0x02, 0x12, 0x02, 0x03, 0x65, 0x6e, 0x76, 0x01, 0x66, 0x00, 0x00, /* import "env" "f" */
    0x03, 0x65, 0x6e, 0x76, 0x01, 0x6d, 0x02, 0x00, 0x01,             /* import "env" "m" */
    0x07, 0x07, 0x01, 0x03, 0x6d, 0x65, 0x6d, 0x02, 0x00,             /* export "mem" */
};

/* (module (memory i64 0)): a memory64 memory. */
static uint8_t const c_test_memory64[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x05, 0x03, 0x01, 0x04, 0x00,
};

/* The code of @p error, which it deletes. */
static isoline_error_code_t c_test_code_of(isoline_error_t* error)
{
    isoline_error_code_t const code = isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/* An engine of the interpreter, with @p feature off unless it is 0; NULL when it could not be made. */
static wasm_engine_t* c_test_engine(isoline_feature_t disabled, isoline_execution_mode_t mode)
{
    isoline_engine_options_t* options = NULL;
    wasm_engine_t* engine = NULL;
    isoline_error_t* error = isoline_engine_options_new(&options);
    if (error == NULL)
        error = isoline_engine_options_set_engine(options, ISOLINE_EXECUTION_ENGINE_INTERPRETER);
    if (error == NULL)
        error = isoline_engine_options_set_mode(options, mode);
    if (error == NULL && disabled != 0)
        error = isoline_engine_options_set_feature(options, disabled, ISOLINE_FEATURE_DISABLED);
    if (error == NULL)
        error = isoline_engine_options_set_module_byte_limit(options, (uint64_t) 1 << 20);
    if (error == NULL)
        error = isoline_engine_new(options, &engine);
    isoline_error_delete(error);
    isoline_engine_options_delete(options);
    return engine;
}

/* Whether @p name holds exactly @p text. */
static int c_test_name_is(wasm_name_t const* name, char const* text)
{
    size_t const length = strlen(text);
    return name != NULL && name->size == length && memcmp(name->data, text, length) == 0;
}

ISOLINE_TEST_CASE(tooLargeRefusedBeforeDecode)
{
    wasm_engine_t* const engine = c_test_engine(0, ISOLINE_EXECUTION_MODE_PRODUCTION);
    uint8_t const one = 0;
    wasm_module_t* module = NULL;
    REQUIRE(engine != NULL);
    /* 3 GiB over one byte: refused by its size alone, the buffer never read past its byte. */
    CHECK(c_test_code_of(isoline_module_new(engine, &one, (size_t) 3 << 30, &module))
          == ISOLINE_ERROR_MODULE_TOO_LARGE);
    CHECK(module == NULL);
    CHECK(c_test_code_of(isoline_module_validate(engine, &one, (size_t) 3 << 30))
          == ISOLINE_ERROR_MODULE_TOO_LARGE);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(decodeErrorMessage)
{
    static uint8_t const badVersion[] = { 0x00, 0x61, 0x73, 0x6d, 0x02, 0x00, 0x00, 0x00 };
    wasm_engine_t* const engine = c_test_engine(0, ISOLINE_EXECUTION_MODE_PRODUCTION);
    wasm_module_t* module = NULL;
    isoline_error_t* error = NULL;
    REQUIRE(engine != NULL);
    error = isoline_module_new(engine, badVersion, sizeof badVersion, &module);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_DECODE);
    CHECK(isoline_error_detail(error) != 0);
    CHECK(strstr(isoline_error_message(error), "unknown binary version") != NULL);
    CHECK(module == NULL);
    isoline_error_delete(error);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(disabledFeatureNamed)
{
    wasm_engine_t* const without = c_test_engine(ISOLINE_FEATURE_MEMORY64, ISOLINE_EXECUTION_MODE_PRODUCTION);
    wasm_engine_t* const with = c_test_engine(0, ISOLINE_EXECUTION_MODE_PRODUCTION);
    wasm_module_t* module = NULL;
    isoline_error_t* error = NULL;
    isoline_feature_t feature = 0;
    REQUIRE(without != NULL && with != NULL);
    error = isoline_module_new(without, c_test_memory64, sizeof c_test_memory64, &module);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_DECODE
          || isoline_error_code(error) == ISOLINE_ERROR_VALIDATION);
    CHECK(isoline_error_feature(error, &feature) && feature == ISOLINE_FEATURE_MEMORY64);
    isoline_error_delete(error);
    CHECK(module == NULL);
    /* Enabled, the same bytes load. */
    CHECK(isoline_module_new(with, c_test_memory64, sizeof c_test_memory64, &module) == NULL);
    wasm_module_delete(module);
    wasm_engine_delete(with);
    wasm_engine_delete(without);
}

ISOLINE_TEST_CASE(validateReportsWithoutKeeping)
{
    wasm_engine_t* const engine = c_test_engine(0, ISOLINE_EXECUTION_MODE_PRODUCTION);
    wasm_store_t* store = NULL;
    wasm_byte_vec_t binary;
    REQUIRE(engine != NULL);
    store = wasm_store_new(engine);
    REQUIRE(store != NULL);
    CHECK(isoline_module_validate(engine, c_test_imports, sizeof c_test_imports) == NULL);
    CHECK(c_test_code_of(isoline_module_validate(engine, c_test_imports, 9)) == ISOLINE_ERROR_DECODE);
    wasm_byte_vec_new(&binary, sizeof c_test_empty, (char const*) c_test_empty);
    CHECK(wasm_module_validate(store, &binary));
    binary.size = 4;
    CHECK(!wasm_module_validate(store, &binary));
    binary.size = sizeof c_test_empty;
    wasm_byte_vec_delete(&binary);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(importsDescribeTruthfully)
{
    wasm_engine_t* const engine = c_test_engine(0, ISOLINE_EXECUTION_MODE_PRODUCTION);
    wasm_module_t* module = NULL;
    wasm_importtype_vec_t imports;
    wasm_exporttype_vec_t exports;
    wasm_functype_t const* function = NULL;
    wasm_memorytype_t const* memory = NULL;
    REQUIRE(engine != NULL);
    REQUIRE(isoline_module_new(engine, c_test_imports, sizeof c_test_imports, &module) == NULL);
    wasm_module_imports(module, &imports);
    REQUIRE(imports.size == 2);
    CHECK(c_test_name_is(wasm_importtype_module(imports.data[0]), "env"));
    CHECK(c_test_name_is(wasm_importtype_name(imports.data[0]), "f"));
    CHECK(wasm_externtype_kind(wasm_importtype_type(imports.data[0])) == WASM_EXTERN_FUNC);
    function = wasm_externtype_as_functype_const(wasm_importtype_type(imports.data[0]));
    REQUIRE(function != NULL);
    CHECK(wasm_functype_params(function)->size == 1);
    CHECK(wasm_valtype_kind(wasm_functype_params(function)->data[0]) == WASM_I32);
    CHECK(wasm_functype_results(function)->size == 0);
    CHECK(c_test_name_is(wasm_importtype_name(imports.data[1]), "m"));
    memory = wasm_externtype_as_memorytype_const(wasm_importtype_type(imports.data[1]));
    REQUIRE(memory != NULL);
    CHECK(wasm_memorytype_limits(memory)->min == 1);
    CHECK(wasm_memorytype_limits(memory)->max == wasm_limits_max_default);
    wasm_importtype_vec_delete(&imports);

    wasm_module_exports(module, &exports);
    REQUIRE(exports.size == 1);
    CHECK(c_test_name_is(wasm_exporttype_name(exports.data[0]), "mem"));
    CHECK(wasm_externtype_kind(wasm_exporttype_type(exports.data[0])) == WASM_EXTERN_MEMORY);
    wasm_exporttype_vec_delete(&exports);

    wasm_module_delete(module);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(wasmHModuleOfAStore)
{
    wasm_engine_t* const engine = c_test_engine(0, ISOLINE_EXECUTION_MODE_PRODUCTION);
    wasm_store_t* store = NULL;
    wasm_module_t* module = NULL;
    wasm_importtype_vec_t imports;
    wasm_byte_vec_t binary;
    REQUIRE(engine != NULL);
    store = wasm_store_new(engine);
    REQUIRE(store != NULL);
    wasm_byte_vec_new(&binary, sizeof c_test_imports, (char const*) c_test_imports);
    module = wasm_module_new(store, &binary);
    REQUIRE(module != NULL);
    wasm_module_imports(module, &imports);
    CHECK(imports.size == 2);
    wasm_importtype_vec_delete(&imports);
    wasm_module_delete(module);
    /* Malformed: NULL, wasm.h's only answer. */
    binary.size = 3;
    CHECK(wasm_module_new(store, &binary) == NULL);
    binary.size = sizeof c_test_imports;
    wasm_byte_vec_delete(&binary);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(obtainAcrossEngineIdentityRefused)
{
    wasm_engine_t* const deterministic = c_test_engine(0, ISOLINE_EXECUTION_MODE_DETERMINISTIC);
    wasm_engine_t* const production = c_test_engine(0, ISOLINE_EXECUTION_MODE_PRODUCTION);
    wasm_store_t* foreign = NULL;
    wasm_store_t* own = NULL;
    wasm_module_t* module = NULL;
    wasm_module_t* obtained = NULL;
    wasm_shared_module_t* shared = NULL;
    REQUIRE(deterministic != NULL && production != NULL);
    foreign = wasm_store_new(production);
    own = wasm_store_new(deterministic);
    REQUIRE(foreign != NULL && own != NULL);
    REQUIRE(isoline_module_new(deterministic, c_test_empty, sizeof c_test_empty, &module) == NULL);
    shared = wasm_module_share(module);
    REQUIRE(shared != NULL);
    CHECK(c_test_code_of(isoline_module_obtain(foreign, shared, &obtained)) == ISOLINE_ERROR_ENGINE_MISMATCH);
    CHECK(obtained == NULL);
    CHECK(wasm_module_obtain(foreign, shared) == NULL);
    obtained = wasm_module_obtain(own, shared);
    CHECK(obtained != NULL);
    wasm_module_delete(obtained);
    wasm_shared_module_delete(shared);
    wasm_module_delete(module);
    wasm_store_delete(own);
    wasm_store_delete(foreign);
    wasm_engine_delete(production);
    wasm_engine_delete(deterministic);
}

ISOLINE_TEST_CASE(sharedAcrossStores)
{
    wasm_engine_t* const engine = c_test_engine(0, ISOLINE_EXECUTION_MODE_PRODUCTION);
    wasm_store_t* first = NULL;
    wasm_store_t* second = NULL;
    wasm_module_t* module = NULL;
    wasm_module_t* one = NULL;
    wasm_module_t* other = NULL;
    wasm_shared_module_t* shared = NULL;
    REQUIRE(engine != NULL);
    first = wasm_store_new(engine);
    second = wasm_store_new(engine);
    REQUIRE(first != NULL && second != NULL);
    REQUIRE(isoline_module_new(engine, c_test_imports, sizeof c_test_imports, &module) == NULL);
    shared = wasm_module_share(module);
    REQUIRE(shared != NULL);
    /* The module outlives what it was shared from. */
    wasm_module_delete(module);
    one = wasm_module_obtain(first, shared);
    other = wasm_module_obtain(second, shared);
    CHECK(one != NULL && other != NULL);
    CHECK(wasm_module_same(one, other));
    wasm_module_delete(other);
    wasm_module_delete(one);
    wasm_shared_module_delete(shared);
    wasm_store_delete(second);
    wasm_store_delete(first);
    wasm_engine_delete(engine);
}

/* How often c_test_finalizer() ran. */
static int c_test_finalized;

static void c_test_finalizer(void* info)
{
    (void) info;
    ++c_test_finalized;
}

ISOLINE_TEST_CASE(hostInfoIsPerObject)
{
    wasm_engine_t* const engine = c_test_engine(0, ISOLINE_EXECUTION_MODE_PRODUCTION);
    wasm_module_t* module = NULL;
    wasm_module_t* copy = NULL;
    wasm_module_t* other = NULL;
    int info = 0;
    REQUIRE(engine != NULL);
    REQUIRE(isoline_module_new(engine, c_test_empty, sizeof c_test_empty, &module) == NULL);
    REQUIRE(isoline_module_new(engine, c_test_empty, sizeof c_test_empty, &other) == NULL);
    c_test_finalized = 0;
    wasm_module_set_host_info_with_finalizer(module, &info, c_test_finalizer);
    copy = wasm_module_copy(module);
    REQUIRE(copy != NULL);
    CHECK(wasm_module_get_host_info(module) == &info);
    CHECK(wasm_module_get_host_info(copy) == NULL);
    CHECK(wasm_module_same(module, copy));
    /* Two loads of the same bytes are two modules. */
    CHECK(!wasm_module_same(module, other));
    wasm_module_delete(copy);
    CHECK(c_test_finalized == 0);
    wasm_module_delete(module);
    CHECK(c_test_finalized == 1);
    wasm_module_delete(other);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(nullArgumentsRefused)
{
    wasm_engine_t* const engine = c_test_engine(0, ISOLINE_EXECUTION_MODE_PRODUCTION);
    wasm_module_t* module = NULL;
    wasm_importtype_vec_t imports;
    REQUIRE(engine != NULL);
    CHECK(c_test_code_of(isoline_module_new(NULL, c_test_empty, sizeof c_test_empty, &module))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_module_new(engine, NULL, 8, &module)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_module_new(engine, c_test_empty, sizeof c_test_empty, NULL))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_module_obtain(NULL, NULL, &module)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_module_new(engine, NULL, 0, &module)) == ISOLINE_ERROR_DECODE);
    CHECK(module == NULL);
    CHECK(wasm_module_new(NULL, NULL) == NULL);
    CHECK(!wasm_module_validate(NULL, NULL));
    CHECK(wasm_module_share(NULL) == NULL);
    CHECK(wasm_module_copy(NULL) == NULL);
    CHECK(wasm_module_get_host_info(NULL) == NULL);
    wasm_module_imports(NULL, &imports);
    CHECK(imports.size == 0 && imports.data == NULL);
    wasm_module_delete(NULL);
    wasm_shared_module_delete(NULL);
    wasm_engine_delete(engine);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
