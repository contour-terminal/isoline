/* SPDX-License-Identifier: Apache-2.0 */
/* Globals, tables and memories as a C program sees them, through the shared library, with no instance: made
 * by the host, read and written, grown, and refused with the reason (a growth past a limit, an index past the
 * end, an immutable global), references and v128s included. */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <isoline/c/isoline.h>

#define C_TEST_SUITE "externs"
#define C_TEST_MEMORY_CASES(X)       \
    X(memoryGrowRefusalReason)       \
    X(hostMemoryDataWithoutInstance) \
    X(memoryDataAfterGrowRefetched)  \
    X(hostMemoryOverLimitNull) X(memory64SizeBeyond32Bits) X(memoryTypeReadsBack)
#define C_TEST_TABLE_CASES(X) X(tableSetPastEndFalse) X(tableGrowWithForeignInit) X(tableOfFunctions)
#define C_TEST_GLOBAL_CASES(X)   \
    X(immutableGlobalSetRefused) \
    X(globalExternrefRoundTrip)  \
    X(globalV128ThroughIsolineVal) X(globalAnyref) X(globalOfAnotherStoresReferenceRefused)
#define C_TEST_OTHER_CASES(X) X(deletedStoreRefuses) X(nullArgumentsRefused)
#define C_TEST_CASES(X) \
    C_TEST_MEMORY_CASES(X) C_TEST_TABLE_CASES(X) C_TEST_GLOBAL_CASES(X) C_TEST_OTHER_CASES(X)
#include "IsolineCTest.h"

/* The code of @p error, which it deletes. */
static isoline_error_code_t c_test_code_of(isoline_error_t* error)
{
    isoline_error_code_t const code = isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/* A store of @p engine with one limit overridden, or NULL. */
static wasm_store_t* c_test_store_with(wasm_engine_t* engine, isoline_limit_t limit, uint64_t value)
{
    isoline_store_options_t* options = NULL;
    wasm_store_t* store = NULL;
    isoline_error_t* error = isoline_store_options_new(&options);
    if (error == NULL)
        error = isoline_store_options_set_limit(options, limit, value);
    if (error == NULL)
        error = isoline_store_new(engine, options, &store);
    isoline_error_delete(error);
    isoline_store_options_delete(options);
    return store;
}

/* A memory of @p pages pages and no maximum, or NULL. */
static wasm_memory_t* c_test_memory(wasm_store_t* store, uint32_t pages)
{
    wasm_limits_t const limits = { pages, wasm_limits_max_default };
    wasm_memorytype_t* const type = wasm_memorytype_new(&limits);
    wasm_memory_t* const memory = wasm_memory_new(store, type);
    wasm_memorytype_delete(type);
    return memory;
}

/* A table of @p size elements of @p kind, each @p init, or NULL. */
static wasm_table_t* c_test_table(wasm_store_t* store, wasm_valkind_t kind, uint32_t size, wasm_ref_t* init)
{
    wasm_limits_t const limits = { size, wasm_limits_max_default };
    wasm_tabletype_t* const type = wasm_tabletype_new(wasm_valtype_new(kind), &limits);
    wasm_table_t* const table = wasm_table_new(store, type, init);
    wasm_tabletype_delete(type);
    return table;
}

/* A global of @p kind and @p mutability holding @p value, or NULL. */
static wasm_global_t* c_test_global(wasm_store_t* store,
                                    wasm_valkind_t kind,
                                    wasm_mutability_t mutability,
                                    wasm_val_t const* value)
{
    wasm_globaltype_t* const type = wasm_globaltype_new(wasm_valtype_new(kind), mutability);
    wasm_global_t* const global = wasm_global_new(store, type, value);
    wasm_globaltype_delete(type);
    return global;
}

static wasm_trap_t* c_test_nothing(wasm_val_vec_t const* args, wasm_val_vec_t* results)
{
    (void) args;
    (void) results;
    return NULL;
}

ISOLINE_TEST_CASE(memoryGrowRefusalReason)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = c_test_store_with(engine, ISOLINE_LIMIT_MEMORY_BYTES, 65536);
    wasm_memory_t* const memory = c_test_memory(store, 1);
    isoline_error_t* error = NULL;
    isoline_refusal_t refusal = 0xFF;
    uint64_t previous = 0;
    REQUIRE(memory != NULL);
    error = isoline_memory_grow(memory, 1, &previous);
    REQUIRE(error != NULL);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_GROWTH_REFUSED);
    CHECK(isoline_error_refusal(error, &refusal) && refusal == ISOLINE_REFUSAL_LIMIT);
    isoline_error_delete(error);
    /* wasm.h says no and nothing more; the memory is unchanged. */
    CHECK(!wasm_memory_grow(memory, 1));
    CHECK(wasm_memory_size(memory) == 1);
    CHECK(isoline_memory_grow(memory, 0, &previous) == NULL && previous == 1);
    wasm_memory_delete(memory);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(hostMemoryDataWithoutInstance)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_memory_t* const memory = c_test_memory(store, 1);
    byte_t* data = NULL;
    REQUIRE(memory != NULL);
    /* memory.c's pattern: a memory of no instance, its bytes reached directly. */
    CHECK(wasm_memory_data_size(memory) == 65536);
    data = wasm_memory_data(memory);
    REQUIRE(data != NULL);
    CHECK(data[0] == 0 && data[65535] == 0);
    data[0] = 42;
    data[65535] = 7;
    CHECK(wasm_memory_data(memory)[0] == 42 && wasm_memory_data(memory)[65535] == 7);
    wasm_memory_delete(memory);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(memoryDataAfterGrowRefetched)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_memory_t* const memory = c_test_memory(store, 1);
    uint64_t pages = 0;
    REQUIRE(memory != NULL);
    wasm_memory_data(memory)[10] = 5;
    REQUIRE(wasm_memory_grow(memory, 2));
    /* The bytes may have moved: refetched, they hold what was written and the new pages, zeroed. */
    CHECK(wasm_memory_size(memory) == 3);
    CHECK(wasm_memory_data_size(memory) == 3 * 65536);
    CHECK(wasm_memory_data(memory)[10] == 5);
    CHECK(wasm_memory_data(memory)[3 * 65536 - 1] == 0);
    CHECK(isoline_memory_size_pages(memory, &pages) == NULL && pages == 3);
    wasm_memory_delete(memory);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(hostMemoryOverLimitNull)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = c_test_store_with(engine, ISOLINE_LIMIT_MEMORY_BYTES, 65536);
    CHECK(c_test_memory(store, 2) == NULL);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(memory64SizeBeyond32Bits)
{
    /* A memory past 2^32 pages needs 4 GiB of the host's even at 1-byte pages, which a test does not take:
     * the size past 32 bits is checked on the type, where wasm.h's 32 bits clamp and isoline_'s 64 do not,
     * and a memory64 the host can afford reads back exactly through both. */
    uint64_t const beyond = (uint64_t) UINT32_MAX + 2;
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    isoline_limits64_t limits;
    isoline_limits64_t read;
    wasm_memorytype_t* type = NULL;
    wasm_memory_t* memory = NULL;
    uint64_t pages = 0;
    memset(&limits, 0, sizeof limits);
    memset(&read, 0, sizeof read);
    limits.struct_size = sizeof limits;
    limits.minimum = beyond;
    read.struct_size = sizeof read;
    REQUIRE(isoline_memorytype_new(&limits, 64, 0, &type) == NULL);
    CHECK(wasm_memorytype_limits(type)->min == wasm_limits_max_default);
    CHECK(isoline_memorytype_limits64(type, &read) == NULL && read.minimum == beyond);
    wasm_memorytype_delete(type);
    limits.minimum = 3;
    REQUIRE(isoline_memorytype_new(&limits, 64, 16, &type) == NULL);
    memory = wasm_memory_new(store, type);
    REQUIRE(memory != NULL);
    CHECK(isoline_memory_size_pages(memory, &pages) == NULL && pages == 3);
    CHECK(wasm_memory_size(memory) == 3 && wasm_memory_data_size(memory) == 3 * 65536);
    REQUIRE(isoline_memory_grow(memory, 1, NULL) == NULL);
    CHECK(isoline_memory_size_pages(memory, &pages) == NULL && pages == 4);
    wasm_memory_delete(memory);
    wasm_memorytype_delete(type);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(memoryTypeReadsBack)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_limits_t const limits = { 1, 4 };
    wasm_memorytype_t* const type = wasm_memorytype_new(&limits);
    wasm_memory_t* const memory = wasm_memory_new(store, type);
    wasm_memorytype_t* read = NULL;
    REQUIRE(memory != NULL);
    REQUIRE(wasm_memory_grow(memory, 1));
    read = wasm_memory_type(memory);
    REQUIRE(read != NULL);
    /* Its minimum is its size now, its maximum the type's. */
    CHECK(wasm_memorytype_limits(read)->min == 2 && wasm_memorytype_limits(read)->max == 4);
    wasm_memorytype_delete(read);
    wasm_memory_delete(memory);
    wasm_memorytype_delete(type);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(tableSetPastEndFalse)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_table_t* const table = c_test_table(store, WASM_EXTERNREF, 2, NULL);
    wasm_foreign_t* const foreign = wasm_foreign_new(store);
    uint64_t size = 0;
    REQUIRE(table != NULL && foreign != NULL);
    CHECK(wasm_table_size(table) == 2);
    CHECK(wasm_table_set(table, 1, wasm_foreign_as_ref(foreign)));
    CHECK(!wasm_table_set(table, 2, wasm_foreign_as_ref(foreign)));
    CHECK(wasm_table_get(table, 2) == NULL);
    CHECK(isoline_table_size(table, &size) == NULL && size == 2);
    wasm_foreign_delete(foreign);
    wasm_table_delete(table);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(tableGrowWithForeignInit)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_table_t* const table = c_test_table(store, WASM_EXTERNREF, 1, NULL);
    wasm_foreign_t* const foreign = wasm_foreign_new(store);
    wasm_ref_t* element = NULL;
    uint64_t previous = 0;
    REQUIRE(table != NULL && foreign != NULL);
    CHECK(wasm_table_grow(table, 2, wasm_foreign_as_ref(foreign)));
    CHECK(wasm_table_size(table) == 3);
    element = wasm_table_get(table, 2);
    CHECK(element != NULL && wasm_foreign_same(wasm_ref_as_foreign(element), foreign));
    wasm_ref_delete(element);
    /* The first element stays null. */
    CHECK(wasm_table_get(table, 0) == NULL);
    CHECK(isoline_table_grow(table, 1, NULL, &previous) == NULL && previous == 3);
    wasm_foreign_delete(foreign);
    wasm_table_delete(table);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(tableOfFunctions)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_functype_t* const type = wasm_functype_new_0_0();
    wasm_func_t* const func = wasm_func_new(store, type, c_test_nothing);
    wasm_table_t* const table = c_test_table(store, WASM_FUNCREF, 1, wasm_func_as_ref(func));
    wasm_foreign_t* const foreign = wasm_foreign_new(store);
    wasm_ref_t* element = NULL;
    wasm_tabletype_t* read = NULL;
    REQUIRE(table != NULL);
    element = wasm_table_get(table, 0);
    CHECK(element != NULL && wasm_func_same(wasm_ref_as_func(element), func));
    wasm_ref_delete(element);
    /* A foreign object is no funcref. */
    CHECK(!wasm_table_set(table, 0, wasm_foreign_as_ref(foreign)));
    CHECK(c_test_code_of(isoline_table_grow(table, 1, wasm_foreign_as_ref(foreign), NULL))
          == ISOLINE_ERROR_VALUE_MISMATCH);
    read = wasm_table_type(table);
    REQUIRE(read != NULL);
    CHECK(wasm_valtype_kind(wasm_tabletype_element(read)) == WASM_FUNCREF);
    wasm_tabletype_delete(read);
    wasm_foreign_delete(foreign);
    wasm_table_delete(table);
    wasm_func_delete(func);
    wasm_functype_delete(type);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(immutableGlobalSetRefused)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_val_t value;
    wasm_val_t read;
    isoline_val_t other;
    wasm_global_t* global = NULL;
    value.kind = WASM_I32;
    value.of.i32 = 7;
    global = c_test_global(store, WASM_I32, WASM_CONST, &value);
    REQUIRE(global != NULL);
    /* wasm.h's set of a const global has no effect; isoline_global_set() says why. */
    value.of.i32 = 8;
    wasm_global_set(global, &value);
    wasm_global_get(global, &read);
    CHECK(read.kind == WASM_I32 && read.of.i32 == 7);
    memset(&other, 0, sizeof other);
    other.kind = WASM_I32;
    other.of.i32 = 9;
    CHECK(c_test_code_of(isoline_global_set(global, &other)) == ISOLINE_ERROR_IMMUTABLE_GLOBAL);
    wasm_global_delete(global);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(globalExternrefRoundTrip)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_foreign_t* const first = wasm_foreign_new(store);
    wasm_foreign_t* const second = wasm_foreign_new(store);
    wasm_val_t value;
    wasm_val_t read;
    wasm_global_t* global = NULL;
    wasm_globaltype_t* type = NULL;
    REQUIRE(first != NULL && second != NULL);
    value.kind = WASM_EXTERNREF;
    value.of.ref = wasm_foreign_as_ref(first);
    global = c_test_global(store, WASM_EXTERNREF, WASM_VAR, &value);
    REQUIRE(global != NULL);
    wasm_global_get(global, &read);
    CHECK(read.kind == WASM_EXTERNREF && wasm_foreign_same(wasm_ref_as_foreign(read.of.ref), first));
    wasm_val_delete(&read);
    value.of.ref = wasm_foreign_as_ref(second);
    wasm_global_set(global, &value);
    wasm_global_get(global, &read);
    CHECK(wasm_foreign_same(wasm_ref_as_foreign(read.of.ref), second));
    wasm_val_delete(&read);
    /* A null is the null of externref. */
    value.of.ref = NULL;
    wasm_global_set(global, &value);
    wasm_global_get(global, &read);
    CHECK(read.kind == WASM_EXTERNREF && read.of.ref == NULL);
    type = wasm_global_type(global);
    REQUIRE(type != NULL);
    CHECK(wasm_globaltype_mutability(type) == WASM_VAR);
    CHECK(wasm_valtype_kind(wasm_globaltype_content(type)) == WASM_EXTERNREF);
    wasm_globaltype_delete(type);
    wasm_global_delete(global);
    wasm_foreign_delete(second);
    wasm_foreign_delete(first);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(globalV128ThroughIsolineVal)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_globaltype_t* const type = wasm_globaltype_new(wasm_valtype_new(ISOLINE_VALKIND_V128), WASM_VAR);
    wasm_val_t zero;
    wasm_val_t read;
    isoline_val_t vector;
    isoline_val_t back;
    wasm_global_t* global = NULL;
    size_t index = 0;
    memset(&zero, 0, sizeof zero);
    memset(&vector, 0, sizeof vector);
    memset(&back, 0, sizeof back);
    vector.kind = ISOLINE_VALKIND_V128;
    for (index = 0; index < 16; ++index)
        vector.of.v128[index] = (uint8_t) (0xF0U - index);
    /* wasm_val_t cannot hold the initial value: isoline_global_new() can. */
    zero.kind = ISOLINE_VALKIND_V128;
    CHECK(wasm_global_new(store, type, &zero) == NULL);
    REQUIRE(isoline_global_new(store, type, &vector, &global) == NULL);
    REQUIRE(isoline_global_get(global, &back) == NULL);
    CHECK(back.kind == ISOLINE_VALKIND_V128 && memcmp(back.of.v128, vector.of.v128, 16) == 0);
    vector.of.v128[0] = 1;
    CHECK(isoline_global_set(global, &vector) == NULL);
    CHECK(isoline_global_get(global, &back) == NULL && back.of.v128[0] == 1);
    /* wasm.h's get has no member for it: a value of kind ISOLINE_VALKIND_INVALID. */
    wasm_global_get(global, &read);
    CHECK(read.kind == ISOLINE_VALKIND_INVALID);
    wasm_global_delete(global);
    wasm_globaltype_delete(type);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(globalAnyref)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_val_t value;
    wasm_val_t read;
    wasm_global_t* global = NULL;
    int32_t number = 0;
    REQUIRE(isoline_ref_i31_new(store, -3, &value.of.ref) == NULL);
    value.kind = ISOLINE_VALKIND_ANYREF;
    global = c_test_global(store, ISOLINE_VALKIND_ANYREF, WASM_VAR, &value);
    wasm_val_delete(&value);
    REQUIRE(global != NULL);
    wasm_global_get(global, &read);
    CHECK(read.kind == ISOLINE_VALKIND_ANYREF);
    CHECK(isoline_ref_i31_value(read.of.ref, &number) && number == -3);
    wasm_val_delete(&read);
    wasm_global_delete(global);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(globalOfAnotherStoresReferenceRefused)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const ours = wasm_store_new(engine);
    wasm_store_t* const theirs = wasm_store_new(engine);
    wasm_foreign_t* const foreign = wasm_foreign_new(theirs);
    wasm_val_t value;
    wasm_global_t* global = NULL;
    isoline_val_t other;
    value.kind = WASM_EXTERNREF;
    value.of.ref = NULL;
    global = c_test_global(ours, WASM_EXTERNREF, WASM_VAR, &value);
    REQUIRE(global != NULL && foreign != NULL);
    value.of.ref = wasm_foreign_as_ref(foreign);
    CHECK(c_test_global(ours, WASM_EXTERNREF, WASM_VAR, &value) == NULL);
    memset(&other, 0, sizeof other);
    other.kind = WASM_EXTERNREF;
    other.of.ref = wasm_foreign_as_ref(foreign);
    CHECK(c_test_code_of(isoline_global_set(global, &other)) == ISOLINE_ERROR_VALUE_MISMATCH);
    wasm_global_delete(global);
    wasm_foreign_delete(foreign);
    wasm_store_delete(theirs);
    wasm_store_delete(ours);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(deletedStoreRefuses)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_memory_t* const memory = c_test_memory(store, 1);
    wasm_table_t* const table = c_test_table(store, WASM_FUNCREF, 1, NULL);
    wasm_val_t value;
    wasm_global_t* global = NULL;
    uint64_t size = 0;
    isoline_val_t read;
    value.kind = WASM_I64;
    value.of.i64 = 1;
    global = c_test_global(store, WASM_I64, WASM_VAR, &value);
    REQUIRE(memory != NULL && table != NULL && global != NULL);
    wasm_store_delete(store);
    CHECK(wasm_memory_data(memory) == NULL && wasm_memory_data_size(memory) == 0
          && !wasm_memory_grow(memory, 1));
    CHECK(wasm_memory_type(memory) == NULL);
    CHECK(wasm_table_size(table) == 0 && wasm_table_get(table, 0) == NULL
          && !wasm_table_grow(table, 1, NULL));
    CHECK(c_test_code_of(isoline_table_size(table, &size)) == ISOLINE_ERROR_STORE_DELETED);
    CHECK(c_test_code_of(isoline_memory_size_pages(memory, &size)) == ISOLINE_ERROR_STORE_DELETED);
    CHECK(c_test_code_of(isoline_global_get(global, &read)) == ISOLINE_ERROR_STORE_DELETED);
    CHECK(wasm_global_type(global) == NULL);
    wasm_global_delete(global);
    wasm_table_delete(table);
    wasm_memory_delete(memory);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(nullArgumentsRefused)
{
    uint64_t size = 0;
    wasm_val_t value;
    CHECK(wasm_global_new(NULL, NULL, NULL) == NULL && wasm_table_new(NULL, NULL, NULL) == NULL);
    CHECK(wasm_table_get(NULL, 0) == NULL && !wasm_table_set(NULL, 0, NULL) && wasm_table_size(NULL) == 0);
    CHECK(wasm_memory_data(NULL) == NULL && wasm_memory_data_size(NULL) == 0 && !wasm_memory_grow(NULL, 1));
    CHECK(c_test_code_of(isoline_table_size(NULL, &size)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_global_set(NULL, NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    wasm_global_get(NULL, &value);
    CHECK(value.kind == ISOLINE_VALKIND_INVALID);
    wasm_global_set(NULL, NULL);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
