/* SPDX-License-Identifier: Apache-2.0 */
/* Hostile input as a C program can give it, through the shared library (plan P17a, Task 17): NULL for every
 * pointer of every function (a table generated from the headers, so a function added is a function checked),
 * sizes no name or vector can have, and vectors whose size lies about the elements behind them. Each is
 * refused, and never reaches a precondition of the C++ code.
 *
 * Labelled memory and run under the build's cap (tests/c/CMakeLists.txt): a size check that is lost would
 * otherwise ask the host for terabytes. */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <isoline/c/isoline.h>

#define C_TEST_SUITE    "hostile"
#define C_TEST_CASES(X) X(nullEverywhere) X(hugeNames) X(lyingVectorSizes)
#include "IsolineCTest.h"

/* What a vector's size claims beyond the two elements behind it. */
#define C_TEST_LIE ((size_t) 1 << 40)

/* (module (func (export "f") (param i32 i32))) */
static uint8_t const c_test_two_parameters[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x06, 0x01, 0x60, 0x02, 0x7f, 0x7f, 0x00, 0x03,
    0x02, 0x01, 0x00, 0x07, 0x05, 0x01, 0x01, 0x66, 0x00, 0x00, 0x0a, 0x04, 0x01, 0x02, 0x00, 0x0b,
};

/* (module (import "a" "f" (func)) (import "a" "g" (func))) */
static uint8_t const c_test_two_imports[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x04, 0x01, 0x60, 0x00, 0x00, 0x02,
    0x0d, 0x02, 0x01, 0x61, 0x01, 0x66, 0x00, 0x00, 0x01, 0x61, 0x01, 0x67, 0x00, 0x00,
};

ISOLINE_TEST_CASE(nullEverywhere)
{
#include "hostile_null_calls.inc"
}

ISOLINE_TEST_CASE(hugeNames)
{
    static char const letters[] = "ab";
    wasm_name_t name = { 0, NULL };
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_byte_vec_t lying = { C_TEST_LIE, (wasm_byte_t*) (uintptr_t) letters };
    wasm_module_t* module = NULL;
    isoline_error_t* error = NULL;
    REQUIRE(store != NULL);
    /* A name no host can hold is the empty name, not an allocation of SIZE_MAX bytes. */
    wasm_name_new(&name, SIZE_MAX, letters);
    CHECK(name.size == 0 && name.data == NULL);
    wasm_name_new_uninitialized(&name, SIZE_MAX / 2);
    CHECK(name.size == 0 && name.data == NULL);
    /* Module bytes whose size claims a terabyte are refused by their size, before one is read. */
    CHECK(wasm_module_new(store, &lying) == NULL);
    CHECK(!wasm_module_validate(store, &lying));
    error = isoline_module_new(engine, (uint8_t const*) letters, C_TEST_LIE, &module);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_MODULE_TOO_LARGE);
    CHECK(module == NULL);
    isoline_error_delete(error);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(lyingVectorSizes)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_byte_vec_t const callee = { sizeof c_test_two_parameters,
                                     (wasm_byte_t*) (uintptr_t) c_test_two_parameters };
    wasm_byte_vec_t const importer = { sizeof c_test_two_imports,
                                       (wasm_byte_t*) (uintptr_t) c_test_two_imports };
    wasm_module_t* const calleeModule = wasm_module_new(store, &callee);
    wasm_module_t* const importerModule = wasm_module_new(store, &importer);
    wasm_extern_vec_t exports = { 0, NULL };
    wasm_instance_t* instance = NULL;
    wasm_func_t* func = NULL;
    wasm_val_t arguments[2];
    isoline_val_t values[2];
    wasm_val_vec_t lyingArguments = { C_TEST_LIE, arguments };
    wasm_val_vec_t results = { 0, NULL };
    wasm_extern_t const* imports[2] = { NULL, NULL };
    wasm_extern_vec_t lyingImports = { C_TEST_LIE, (wasm_extern_t**) (uintptr_t) imports };
    wasm_trap_t* trap = NULL;
    isoline_error_t* error = NULL;
    REQUIRE(calleeModule != NULL && importerModule != NULL);
    instance = wasm_instance_new(store, calleeModule, NULL, NULL);
    REQUIRE(instance != NULL);
    wasm_instance_exports(instance, &exports);
    REQUIRE(exports.size == 1);
    func = wasm_extern_as_func(exports.data[0]);
    REQUIRE(func != NULL);
    memset(arguments, 0, sizeof arguments);
    memset(values, 0, sizeof values);
    arguments[0].kind = arguments[1].kind = WASM_I32;
    values[0].kind = values[1].kind = WASM_I32;

    /* Calls: the count is checked against the type before an argument is read. */
    trap = wasm_func_call(func, &lyingArguments, &results);
    CHECK(trap != NULL);
    wasm_trap_delete(trap);
    trap = NULL;
    error = isoline_func_call(func, values, C_TEST_LIE, NULL, 0, &trap);
    CHECK(error != NULL);
    CHECK(trap == NULL);
    isoline_error_delete(error);

    /* Instantiation: the count is checked against the module's imports before an import is read. */
    trap = NULL;
    CHECK(wasm_instance_new(store, importerModule, &lyingImports, &trap) == NULL);
    wasm_trap_delete(trap);
    trap = NULL;
    error = isoline_instance_new(store, importerModule, imports, C_TEST_LIE, &instance, &trap);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_IMPORT_COUNT_MISMATCH);
    isoline_error_delete(error);

    wasm_extern_vec_delete(&exports);
    wasm_instance_delete(instance);
    wasm_module_delete(calleeModule);
    wasm_module_delete(importerModule);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
