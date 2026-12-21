/* SPDX-License-Identifier: Apache-2.0 */
/* The re-entrancy table (docs/c-api.md, src/isoline/c/detail/ReentrancyRows.hpp) walked row by row: each
 * row's calls made from inside a host function, on the store being driven, give the row's outcome. */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <isoline/c/isoline.h>

#define C_TEST_SUITE    "reentrancy"
#define C_TEST_CASES(X) X(everyRowBehaves) X(storeDeleteIsDeferred) X(finalizerFindsStoreDeleted)
#include "IsolineCTest.h"

/* (module (import "h" "f" (func $f)) (func (export "run") call $f)) */
static uint8_t const c_test_module[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x04, 0x01, 0x60, 0x00, 0x00, 0x02,
    0x07, 0x01, 0x01, 0x68, 0x01, 0x66, 0x00, 0x00, 0x03, 0x02, 0x01, 0x00, 0x07, 0x07, 0x01,
    0x03, 0x72, 0x75, 0x6e, 0x00, 0x01, 0x0a, 0x06, 0x01, 0x04, 0x00, 0x10, 0x00, 0x0b,
};

/* What a row's calls came to. */
enum c_test_outcome
{
    C_TEST_ALLOWED,
    C_TEST_DEFERRED,
    C_TEST_REFUSED,
    C_TEST_UNEXPECTED,
};

/* What the rows reach: the store being driven and its handles, and another store. */
static wasm_store_t* c_test_store;
static wasm_store_t* c_test_other;
static wasm_module_t* c_test_loaded;
static wasm_func_t* c_test_noop;
static wasm_memory_t* c_test_memory;
static wasm_table_t* c_test_table;
static wasm_global_t* c_test_global;
static wasm_globaltype_t* c_test_global_type;
static wasm_tabletype_t* c_test_table_type;
static wasm_functype_t* c_test_type;
static wasm_memorytype_t* c_test_memory_type;

/* The code of @p error, which it deletes. */
static isoline_error_code_t c_test_code_of(isoline_error_t* error)
{
    isoline_error_code_t const code = isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

static wasm_trap_t* c_test_nothing(wasm_val_vec_t const* args, wasm_val_vec_t* results)
{
    (void) args;
    (void) results;
    return NULL;
}

static wasm_trap_t* ISOLINE_CALL c_test_isoline_nothing(void* context,
                                                        isoline_caller_t* caller,
                                                        isoline_val_t const* arguments,
                                                        size_t argumentCount,
                                                        isoline_val_t* results,
                                                        size_t resultCount)
{
    (void) context;
    (void) caller;
    (void) arguments;
    (void) argumentCount;
    (void) results;
    (void) resultCount;
    return NULL;
}

/* Row "wasm_func_call, isoline_func_call, isoline_caller_invoke": a nested call. */
static int c_test_row_call(void)
{
    wasm_val_vec_t none = WASM_EMPTY_VEC;
    wasm_trap_t* const trap = wasm_func_call(c_test_noop, &none, &none);
    isoline_error_t* const error = isoline_func_call(c_test_noop, NULL, 0, NULL, 0, NULL);
    int const allowed = trap == NULL && error == NULL;
    wasm_trap_delete(trap);
    isoline_error_delete(error);
    return allowed ? C_TEST_ALLOWED : C_TEST_UNEXPECTED;
}

/* Row "accessors, *_type, host info, wasm_ref_*, wasm_foreign_new". */
static int c_test_row_access(void)
{
    static int info = 3;
    wasm_foreign_t* const foreign = wasm_foreign_new(c_test_store);
    wasm_ref_t* const copy = wasm_ref_copy(wasm_foreign_as_ref_const(foreign));
    int allowed = wasm_memory_size(c_test_memory) >= 1 && foreign != NULL && copy != NULL;
    wasm_memory_set_host_info(c_test_memory, &info);
    allowed = allowed && wasm_memory_get_host_info(c_test_memory) == &info;
    {
        wasm_val_t value;
        wasm_ref_t* element = NULL;
        value.kind = WASM_I32;
        value.of.i32 = 11;
        wasm_global_set(c_test_global, &value);
        value.of.i32 = 0;
        wasm_global_get(c_test_global, &value);
        allowed = allowed && value.of.i32 == 11;
        allowed = allowed && wasm_table_set(c_test_table, 0, wasm_func_as_ref(c_test_noop));
        element = wasm_table_get(c_test_table, 0);
        allowed = allowed && element != NULL && wasm_func_same(wasm_ref_as_func(element), c_test_noop);
        wasm_ref_delete(element);
    }
    wasm_ref_delete(copy);
    wasm_foreign_delete(foreign);
    return allowed ? C_TEST_ALLOWED : C_TEST_UNEXPECTED;
}

/* Row "wasm_memory_grow, wasm_table_grow, isoline_*_grow". */
static int c_test_row_grow(void)
{
    uint64_t previous = 0;
    isoline_error_t* const error = isoline_memory_grow(c_test_memory, 1, &previous);
    int const allowed = error == NULL && previous >= 1 && wasm_memory_grow(c_test_memory, 1)
                        && wasm_table_grow(c_test_table, 1, NULL)
                        && wasm_memory_data_size(c_test_memory) == (size_t) (previous + 2) * 65536;
    isoline_error_delete(error);
    return allowed ? C_TEST_ALLOWED : C_TEST_UNEXPECTED;
}

/* Row "*_delete of a handle, wasm_engine_delete, wasm_module_delete". */
static int c_test_row_handle_delete(void)
{
    wasm_func_t* const copy = wasm_func_copy(c_test_noop);
    wasm_module_t* const module = wasm_module_copy(c_test_loaded);
    int const allowed = copy != NULL && module != NULL;
    wasm_func_delete(copy);
    wasm_module_delete(module);
    return allowed ? C_TEST_ALLOWED : C_TEST_UNEXPECTED;
}

/* Row "wasm_instance_new, wasm_func_new*, wasm_{memory,table,global}_new, isoline_instance_new,
 * isoline_func_new": refused, so that no store vector grows under an activation. */
static int c_test_row_define(void)
{
    wasm_func_t* func = NULL;
    wasm_instance_t* instance = NULL;
    wasm_trap_t* trap = NULL;
    wasm_extern_t const* imports[1];
    wasm_extern_t* externs[1];
    wasm_extern_vec_t importVector;
    wasm_val_t zero;
    int refused = wasm_func_new(c_test_store, c_test_type, c_test_nothing) == NULL;
    refused = refused && wasm_memory_new(c_test_store, c_test_memory_type) == NULL;
    refused = refused && wasm_table_new(c_test_store, c_test_table_type, NULL) == NULL;
    zero.kind = WASM_I32;
    zero.of.i32 = 0;
    refused = refused && wasm_global_new(c_test_store, c_test_global_type, &zero) == NULL;
    refused = refused
              && c_test_code_of(
                     isoline_func_new(c_test_store, c_test_type, c_test_isoline_nothing, NULL, NULL, &func))
                     == ISOLINE_ERROR_REENTRANT_CALL;
    imports[0] = wasm_func_as_extern_const(c_test_noop);
    refused =
        refused
        && c_test_code_of(isoline_instance_new(c_test_store, c_test_loaded, imports, 1, &instance, &trap))
               == ISOLINE_ERROR_REENTRANT_CALL;
    externs[0] = wasm_func_as_extern(c_test_noop);
    importVector.size = 1;
    importVector.data = externs;
    instance = wasm_instance_new(c_test_store, c_test_loaded, &importVector, &trap);
    refused = refused && instance == NULL && trap != NULL;
    wasm_trap_delete(trap);
    return refused ? C_TEST_REFUSED : C_TEST_UNEXPECTED;
}

/* Row "isoline_interrupt_handle_*". */
static int c_test_row_interrupt(void)
{
    isoline_interrupt_handle_t* const handle = isoline_store_interrupt_handle(c_test_store);
    int const allowed = handle != NULL;
    isoline_interrupt_handle_delete(handle);
    return allowed ? C_TEST_ALLOWED : C_TEST_UNEXPECTED;
}

/* Row "calls on another store": an independent unit, defining included. */
static int c_test_row_other_store(void)
{
    wasm_memory_t* const memory = wasm_memory_new(c_test_other, c_test_memory_type);
    int const allowed = memory != NULL;
    wasm_memory_delete(memory);
    return allowed ? C_TEST_ALLOWED : C_TEST_UNEXPECTED;
}

/* One row of the table, as the C test walks it. */
struct c_test_row
{
    char const* calls;
    int expected;
    int (*run)(void);
};

static struct c_test_row const c_test_rows[] = {
    { "wasm_func_call, isoline_func_call, isoline_caller_invoke", C_TEST_ALLOWED, c_test_row_call },
    { "global, table and memory accessors, *_type, host info, wasm_ref_*, wasm_foreign_new",
      C_TEST_ALLOWED,
      c_test_row_access },
    { "wasm_memory_grow, wasm_table_grow, isoline_*_grow", C_TEST_ALLOWED, c_test_row_grow },
    { "*_delete of a handle, wasm_engine_delete, wasm_module_delete",
      C_TEST_ALLOWED,
      c_test_row_handle_delete },
    { "wasm_instance_new, wasm_func_new*, wasm_{memory,table,global}_new, isoline_instance_new, "
      "isoline_func_new",
      C_TEST_REFUSED,
      c_test_row_define },
    { "isoline_interrupt_handle_*", C_TEST_ALLOWED, c_test_row_interrupt },
    { "calls on another store", C_TEST_ALLOWED, c_test_row_other_store },
};

/* The row the host function runs, and what it came to. */
static size_t c_test_row_index;
static int c_test_observed;

static wasm_trap_t* c_test_reenter(wasm_val_vec_t const* args, wasm_val_vec_t* results)
{
    (void) args;
    (void) results;
    c_test_observed = c_test_rows[c_test_row_index].run();
    return NULL;
}

/* The world the rows run in: a store, a module importing one function, a no-op host function and a memory. */
static int c_test_world_new(wasm_engine_t* engine, wasm_func_callback_t body, wasm_instance_t** instance)
{
    wasm_limits_t const limits = { 1, wasm_limits_max_default };
    wasm_extern_t const* imports[1];
    wasm_func_t* host = NULL;
    wasm_trap_t* trap = NULL;
    isoline_error_t* error = NULL;
    c_test_store = wasm_store_new(engine);
    c_test_other = wasm_store_new(engine);
    c_test_type = wasm_functype_new_0_0();
    c_test_memory_type = wasm_memorytype_new(&limits);
    isoline_error_delete(isoline_module_new(engine, c_test_module, sizeof c_test_module, &c_test_loaded));
    c_test_noop = wasm_func_new(c_test_store, c_test_type, c_test_nothing);
    c_test_memory = wasm_memory_new(c_test_store, c_test_memory_type);
    c_test_global_type = wasm_globaltype_new(wasm_valtype_new_i32(), WASM_VAR);
    c_test_table_type = wasm_tabletype_new(wasm_valtype_new_funcref(), &limits);
    {
        wasm_val_t zero;
        zero.kind = WASM_I32;
        zero.of.i32 = 0;
        c_test_global = wasm_global_new(c_test_store, c_test_global_type, &zero);
    }
    c_test_table = wasm_table_new(c_test_store, c_test_table_type, NULL);
    host = wasm_func_new(c_test_store, c_test_type, body);
    if (c_test_loaded == NULL || host == NULL || c_test_global == NULL || c_test_table == NULL)
        return 0;
    imports[0] = wasm_func_as_extern_const(host);
    error = isoline_instance_new(c_test_store, c_test_loaded, imports, 1, instance, &trap);
    isoline_error_delete(error);
    wasm_trap_delete(trap);
    wasm_func_delete(host);
    return *instance != NULL;
}

/* Deletes what c_test_world_new() made, the driven store unless @p storeGone. */
static void c_test_world_delete(wasm_instance_t* instance, int storeGone)
{
    wasm_instance_delete(instance);
    wasm_memory_delete(c_test_memory);
    wasm_table_delete(c_test_table);
    wasm_global_delete(c_test_global);
    wasm_tabletype_delete(c_test_table_type);
    wasm_globaltype_delete(c_test_global_type);
    wasm_func_delete(c_test_noop);
    wasm_module_delete(c_test_loaded);
    wasm_functype_delete(c_test_type);
    wasm_memorytype_delete(c_test_memory_type);
    if (!storeGone)
        wasm_store_delete(c_test_store);
    wasm_store_delete(c_test_other);
    c_test_loaded = NULL;
}

/* The export "run" of @p instance, called. */
static int c_test_run(wasm_instance_t* instance)
{
    wasm_extern_vec_t exports;
    wasm_val_vec_t none = WASM_EMPTY_VEC;
    wasm_trap_t* trap = NULL;
    wasm_instance_exports(instance, &exports);
    if (exports.size == 1)
        trap = wasm_func_call(wasm_extern_as_func(exports.data[0]), &none, &none);
    wasm_extern_vec_delete(&exports);
    if (trap == NULL)
        return 1;
    wasm_trap_delete(trap);
    return 0;
}

ISOLINE_TEST_CASE(everyRowBehaves)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_instance_t* instance = NULL;
    REQUIRE(c_test_world_new(engine, c_test_reenter, &instance));
    for (c_test_row_index = 0; c_test_row_index < sizeof c_test_rows / sizeof c_test_rows[0];
         ++c_test_row_index)
    {
        c_test_observed = C_TEST_UNEXPECTED;
        CHECK(c_test_run(instance));
        if (c_test_observed != c_test_rows[c_test_row_index].expected)
            fprintf(stderr, "row \"%s\": outcome %d\n", c_test_rows[c_test_row_index].calls, c_test_observed);
        CHECK(c_test_observed == c_test_rows[c_test_row_index].expected);
    }
    /* Outside a call, defining is allowed again. */
    {
        wasm_func_t* const func = wasm_func_new(c_test_store, c_test_type, c_test_nothing);
        CHECK(func != NULL);
        wasm_func_delete(func);
    }
    c_test_world_delete(instance, 0);
    wasm_engine_delete(engine);
}

static wasm_trap_t* c_test_delete_store(wasm_val_vec_t const* args, wasm_val_vec_t* results)
{
    (void) args;
    (void) results;
    wasm_store_delete(c_test_store);
    /* Deferred: the store lives on under this call, but every later call on it is refused. */
    c_test_observed =
        wasm_memory_size(c_test_memory) == 0
                && c_test_code_of(isoline_memory_grow(c_test_memory, 1, NULL)) == ISOLINE_ERROR_STORE_DELETED
            ? C_TEST_DEFERRED
            : C_TEST_UNEXPECTED;
    return NULL;
}

ISOLINE_TEST_CASE(storeDeleteIsDeferred)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_instance_t* instance = NULL;
    REQUIRE(c_test_world_new(engine, c_test_delete_store, &instance));
    c_test_observed = C_TEST_UNEXPECTED;
    CHECK(c_test_run(instance));
    CHECK(c_test_observed == C_TEST_DEFERRED);
    c_test_world_delete(instance, 1);
    wasm_engine_delete(engine);
}

/* What the finalizer below found. */
static int c_test_finalizer_found;

static void c_test_finalize(void* info)
{
    (void) info;
    c_test_finalizer_found =
        wasm_memory_size(c_test_memory) == 0
        && c_test_code_of(isoline_memory_grow(c_test_memory, 1, NULL)) == ISOLINE_ERROR_STORE_DELETED;
}

ISOLINE_TEST_CASE(finalizerFindsStoreDeleted)
{
    static int info = 4;
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_instance_t* instance = NULL;
    REQUIRE(c_test_world_new(engine, c_test_nothing, &instance));
    wasm_memory_set_host_info_with_finalizer(c_test_memory, &info, c_test_finalize);
    c_test_finalizer_found = 0;
    wasm_store_delete(c_test_store);
    CHECK(c_test_finalizer_found);
    c_test_world_delete(instance, 1);
    wasm_engine_delete(engine);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
