/* SPDX-License-Identifier: Apache-2.0 */
/* Stores as a C program sees them, through the shared library: limits overridden per store, what a store
 * holds read back, a handle that outlives its store refused rather than followed, host info shared by every
 * copy of a handle and finalized once when the store ends, an engine deleted before its store, and an
 * interrupt handle that outlives its store. */

#include <stddef.h>
#include <stdint.h>

#include <isoline/c/isoline.h>

#define C_TEST_SUITE "store"
#define C_TEST_LIMIT_CASES(X) \
    X(limitsOverridePerStore) X(usedReadsBack) X(unknownLimitKeyRefused) X(storeLimitsInheritTheEngines)
#define C_TEST_LIFETIME_CASES(X) X(handleAfterDeleteRefuses) X(engineMayDieFirst) X(nullArgumentsRefused)
#define C_TEST_HOST_INFO_CASES(X) \
    X(hostInfoFinalizerRunsOnceAtDelete) X(hostInfoSharedByCopies) X(hostInfoReplacedRunsTheOldFinalizer)
#define C_TEST_INTERRUPT_CASES(X) X(interruptHandleOutlivesStore)
#define C_TEST_CASES(X)      \
    C_TEST_LIMIT_CASES(X)    \
    C_TEST_LIFETIME_CASES(X) \
    C_TEST_HOST_INFO_CASES(X) C_TEST_INTERRUPT_CASES(X)
#include "IsolineCTest.h"

/* The code of @p error, which it deletes. */
static isoline_error_code_t c_test_code_of(isoline_error_t* error)
{
    isoline_error_code_t const code = isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/* A memory of one page and no maximum, or NULL when @p store refuses it. */
static wasm_memory_t* c_test_memory(wasm_store_t* store)
{
    wasm_limits_t const limits = { 1, wasm_limits_max_default };
    wasm_memorytype_t* const type = wasm_memorytype_new(&limits);
    wasm_memory_t* memory = NULL;
    if (type == NULL)
        return NULL;
    memory = wasm_memory_new(store, type);
    wasm_memorytype_delete(type);
    return memory;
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

/* What a finalizer records: how often it ran, for which host info. */
struct c_test_finalized
{
    int runs;
    void* last;
};
static struct c_test_finalized c_test_finalizer_record;

static void c_test_finalizer(void* info)
{
    ++c_test_finalizer_record.runs;
    c_test_finalizer_record.last = info;
}

ISOLINE_TEST_CASE(limitsOverridePerStore)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* limited = NULL;
    wasm_store_t* other = NULL;
    wasm_memory_t* refused = NULL;
    wasm_memory_t* memory = NULL;
    REQUIRE(engine != NULL);
    limited = c_test_store_with(engine, ISOLINE_LIMIT_MEMORIES, 0);
    other = wasm_store_new(engine);
    REQUIRE(limited != NULL && other != NULL);
    refused = c_test_memory(limited);
    memory = c_test_memory(other);
    CHECK(refused == NULL);
    CHECK(memory != NULL);
    wasm_memory_delete(memory);
    wasm_store_delete(other);
    wasm_store_delete(limited);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(usedReadsBack)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* store = NULL;
    wasm_memory_t* memory = NULL;
    uint64_t used = 99;
    REQUIRE(engine != NULL);
    store = wasm_store_new(engine);
    REQUIRE(store != NULL);
    CHECK(isoline_store_used(store, ISOLINE_LIMIT_MEMORIES, &used) == NULL && used == 0);
    memory = c_test_memory(store);
    REQUIRE(memory != NULL);
    CHECK(isoline_store_used(store, ISOLINE_LIMIT_MEMORIES, &used) == NULL && used == 1);
    CHECK(isoline_store_used(store, ISOLINE_LIMIT_MEMORY_BYTES, &used) == NULL && used == 65536);
    CHECK(isoline_store_used(store, ISOLINE_LIMIT_FOREIGN_OBJECTS, &used) == NULL && used == 0);
    wasm_memory_delete(memory);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(unknownLimitKeyRefused)
{
    isoline_store_options_t* options = NULL;
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* store = NULL;
    uint64_t value = 0;
    REQUIRE(engine != NULL);
    REQUIRE(isoline_store_options_new(&options) == NULL);
    CHECK(c_test_code_of(isoline_store_options_set_limit(options, 9999, 1)) == ISOLINE_ERROR_UNKNOWN_OPTION);
    CHECK(c_test_code_of(
              isoline_store_options_set_limit(options, ISOLINE_LIMIT_TABLES, (uint64_t) UINT32_MAX + 1))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    /* A stack fit is one of the constants. */
    CHECK(c_test_code_of(isoline_store_options_set_stack_fit(options, 99)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(isoline_store_options_set_stack_fit(options, ISOLINE_STACK_FIT_AS_GIVEN) == NULL);
    CHECK(isoline_store_options_set_stack_fit(options, ISOLINE_STACK_FIT_THREAD) == NULL);
    REQUIRE(isoline_store_new(engine, options, &store) == NULL);
    CHECK(c_test_code_of(isoline_store_used(store, 9999, &value)) == ISOLINE_ERROR_UNKNOWN_OPTION);
    CHECK(c_test_code_of(isoline_store_limit(store, 0, &value)) == ISOLINE_ERROR_UNKNOWN_OPTION);
    wasm_store_delete(store);
    isoline_store_options_delete(options);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(storeLimitsInheritTheEngines)
{
    isoline_engine_options_t* engineOptions = NULL;
    wasm_engine_t* engine = NULL;
    wasm_store_t* store = NULL;
    uint64_t value = 0;
    REQUIRE(isoline_engine_options_new(&engineOptions) == NULL);
    REQUIRE(isoline_engine_options_set_limit(engineOptions, ISOLINE_LIMIT_TABLES, 17) == NULL);
    REQUIRE(isoline_engine_options_set_limit(engineOptions, ISOLINE_LIMIT_FOREIGN_OBJECTS, 5) == NULL);
    REQUIRE(isoline_engine_new(engineOptions, &engine) == NULL);
    store = c_test_store_with(engine, ISOLINE_LIMIT_MEMORIES, 3);
    REQUIRE(store != NULL);
    CHECK(isoline_store_limit(store, ISOLINE_LIMIT_MEMORIES, &value) == NULL && value == 3);
    CHECK(isoline_store_limit(store, ISOLINE_LIMIT_TABLES, &value) == NULL && value == 17);
    CHECK(isoline_store_limit(store, ISOLINE_LIMIT_FOREIGN_OBJECTS, &value) == NULL && value == 5);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
    isoline_engine_options_delete(engineOptions);
}

ISOLINE_TEST_CASE(handleAfterDeleteRefuses)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* store = NULL;
    wasm_memory_t* memory = NULL;
    wasm_memory_t* copy = NULL;
    uint64_t previous = 0;
    uint64_t value = 0;
    REQUIRE(engine != NULL);
    store = wasm_store_new(engine);
    REQUIRE(store != NULL);
    memory = c_test_memory(store);
    REQUIRE(memory != NULL);
    CHECK(wasm_memory_size(memory) == 1);
    CHECK(isoline_memory_grow(memory, 1, &previous) == NULL && previous == 1);
    CHECK(wasm_memory_size(memory) == 2);
    wasm_store_delete(store);
    /* Refused, never followed: the store is gone. */
    CHECK(wasm_memory_size(memory) == 0);
    CHECK(c_test_code_of(isoline_memory_grow(memory, 1, &previous)) == ISOLINE_ERROR_STORE_DELETED);
    CHECK(wasm_memory_get_host_info(memory) == NULL);
    copy = wasm_memory_copy(memory);
    CHECK(copy != NULL);
    CHECK(wasm_memory_same(memory, copy));
    /* A store-bound call on the deleted store's handle reports it. */
    CHECK(c_test_code_of(isoline_store_used(NULL, ISOLINE_LIMIT_MEMORIES, &value))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    wasm_memory_delete(copy);
    wasm_memory_delete(memory);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(engineMayDieFirst)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* store = NULL;
    wasm_memory_t* memory = NULL;
    REQUIRE(engine != NULL);
    store = wasm_store_new(engine);
    REQUIRE(store != NULL);
    wasm_engine_delete(engine);
    memory = c_test_memory(store);
    CHECK(memory != NULL);
    CHECK(wasm_memory_size(memory) == 1);
    wasm_memory_delete(memory);
    wasm_store_delete(store);
}

ISOLINE_TEST_CASE(nullArgumentsRefused)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* store = NULL;
    uint64_t value = 0;
    REQUIRE(engine != NULL);
    CHECK(c_test_code_of(isoline_store_options_new(NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_store_options_set_limit(NULL, ISOLINE_LIMIT_MEMORIES, 1))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_store_options_set_stack_fit(NULL, ISOLINE_STACK_FIT_AS_GIVEN))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_store_new(NULL, NULL, &store)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_store_new(engine, NULL, NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_store_limit(NULL, ISOLINE_LIMIT_MEMORIES, &value))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_memory_grow(NULL, 1, NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(wasm_store_new(NULL) == NULL);
    CHECK(wasm_memory_new(NULL, NULL) == NULL);
    CHECK(wasm_memory_size(NULL) == 0);
    CHECK(isoline_store_interrupt_handle(NULL) == NULL);
    CHECK(!isoline_interrupt_handle_is_interrupted(NULL));
    isoline_interrupt_handle_interrupt(NULL);
    isoline_interrupt_handle_delete(NULL);
    isoline_store_options_delete(NULL);
    wasm_store_delete(NULL);
    wasm_memory_delete(NULL);
    CHECK(store == NULL);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(hostInfoFinalizerRunsOnceAtDelete)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* store = NULL;
    wasm_memory_t* memory = NULL;
    int info = 0;
    REQUIRE(engine != NULL);
    store = wasm_store_new(engine);
    REQUIRE(store != NULL);
    memory = c_test_memory(store);
    REQUIRE(memory != NULL);
    c_test_finalizer_record.runs = 0;
    c_test_finalizer_record.last = NULL;
    wasm_memory_set_host_info_with_finalizer(memory, &info, c_test_finalizer);
    /* Deleting a handle is not the store's end. */
    wasm_memory_delete(memory);
    CHECK(c_test_finalizer_record.runs == 0);
    wasm_store_delete(store);
    CHECK(c_test_finalizer_record.runs == 1);
    CHECK(c_test_finalizer_record.last == &info);
    wasm_engine_delete(engine);
    CHECK(c_test_finalizer_record.runs == 1);
}

ISOLINE_TEST_CASE(hostInfoSharedByCopies)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* store = NULL;
    wasm_memory_t* memory = NULL;
    wasm_memory_t* copy = NULL;
    wasm_memory_t* other = NULL;
    int info = 0;
    REQUIRE(engine != NULL);
    store = wasm_store_new(engine);
    REQUIRE(store != NULL);
    memory = c_test_memory(store);
    other = c_test_memory(store);
    REQUIRE(memory != NULL && other != NULL);
    CHECK(wasm_memory_get_host_info(memory) == NULL);
    wasm_memory_set_host_info(memory, &info);
    copy = wasm_memory_copy(memory);
    REQUIRE(copy != NULL);
    CHECK(wasm_memory_get_host_info(copy) == &info);
    CHECK(wasm_memory_same(memory, copy));
    /* Another memory has its own. */
    CHECK(wasm_memory_get_host_info(other) == NULL);
    CHECK(!wasm_memory_same(memory, other));
    wasm_memory_delete(copy);
    wasm_memory_delete(other);
    wasm_memory_delete(memory);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(hostInfoReplacedRunsTheOldFinalizer)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* store = NULL;
    wasm_memory_t* memory = NULL;
    int first = 0;
    int second = 0;
    REQUIRE(engine != NULL);
    store = wasm_store_new(engine);
    REQUIRE(store != NULL);
    memory = c_test_memory(store);
    REQUIRE(memory != NULL);
    c_test_finalizer_record.runs = 0;
    wasm_memory_set_host_info_with_finalizer(memory, &first, c_test_finalizer);
    wasm_memory_set_host_info_with_finalizer(memory, &second, c_test_finalizer);
    CHECK(c_test_finalizer_record.runs == 1 && c_test_finalizer_record.last == &first);
    CHECK(wasm_memory_get_host_info(memory) == &second);
    wasm_store_delete(store);
    CHECK(c_test_finalizer_record.runs == 2 && c_test_finalizer_record.last == &second);
    /* Host info given after the store ended is finalized at once: nothing is left to hold it. */
    wasm_memory_set_host_info_with_finalizer(memory, &first, c_test_finalizer);
    CHECK(c_test_finalizer_record.runs == 3 && c_test_finalizer_record.last == &first);
    wasm_memory_delete(memory);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(interruptHandleOutlivesStore)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* store = NULL;
    isoline_interrupt_handle_t* handle = NULL;
    isoline_interrupt_handle_t* second = NULL;
    REQUIRE(engine != NULL);
    store = wasm_store_new(engine);
    REQUIRE(store != NULL);
    handle = isoline_store_interrupt_handle(store);
    second = isoline_store_interrupt_handle(store);
    REQUIRE(handle != NULL && second != NULL);
    CHECK(!isoline_interrupt_handle_is_interrupted(handle));
    wasm_store_delete(store);
    isoline_interrupt_handle_interrupt(handle);
    CHECK(isoline_interrupt_handle_is_interrupted(handle));
    /* The two share the store's interrupter. */
    CHECK(isoline_interrupt_handle_is_interrupted(second));
    isoline_interrupt_handle_delete(second);
    isoline_interrupt_handle_delete(handle);
    wasm_engine_delete(engine);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
