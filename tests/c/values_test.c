/* SPDX-License-Identifier: Apache-2.0 */
/* Values and references as a C program sees them, through the shared library: wasm_val_t and isoline_val_t
 * copied and deleted, foreign objects capped per store and finalized in slot order when the store ends,
 * references compared across copies and casts, and i31 references made and read. */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if !defined(_WIN32)
    #include <sys/resource.h>
#endif

#include <isoline/c/isoline.h>

#define C_TEST_SUITE          "values"
#define C_TEST_VALUE_CASES(X) X(copyOwnsItsReference) X(deleteLeavesNoReference) X(isolineValLayout)
#define C_TEST_FOREIGN_CASES(X) \
    X(capRefuses) X(finalizersInSlotOrder) X(foreignHostInfoSharedByCopies) X(foreignAfterStoreDeleteRefused)
#define C_TEST_REF_CASES(X) \
    X(sameAcrossCopies) X(castsGiveTheSameObject) X(i31RoundTrip) X(refHeapNamesTheReferent) X(nullRefused)
#define C_TEST_CASES(X) C_TEST_VALUE_CASES(X) C_TEST_FOREIGN_CASES(X) C_TEST_REF_CASES(X)
#include "IsolineCTest.h"

/* The code of @p error, which it deletes. */
static isoline_error_code_t c_test_code_of(isoline_error_t* error)
{
    isoline_error_code_t const code = isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/* A store of @p engine with at most @p foreigns foreign objects, or NULL. */
static wasm_store_t* c_test_store_with_foreigns(wasm_engine_t* engine, uint64_t foreigns)
{
    isoline_store_options_t* options = NULL;
    wasm_store_t* store = NULL;
    isoline_error_t* error = isoline_store_options_new(&options);
    if (error == NULL)
        error = isoline_store_options_set_limit(options, ISOLINE_LIMIT_FOREIGN_OBJECTS, foreigns);
    if (error == NULL)
        error = isoline_store_new(engine, options, &store);
    isoline_error_delete(error);
    isoline_store_options_delete(options);
    return store;
}

/* The order the finalizers below ran in, and how many ran. */
static int c_test_finalized[8];
static size_t c_test_finalized_count;

static void ISOLINE_CALL c_test_record(void* info)
{
    if (c_test_finalized_count < sizeof c_test_finalized / sizeof c_test_finalized[0])
        c_test_finalized[c_test_finalized_count] = *(int*) info;
    ++c_test_finalized_count;
}

#if !defined(_WIN32)
/* The peak resident set of the process, in bytes (ru_maxrss: kibibytes on Linux, bytes on macOS). */
static uint64_t c_test_peak_rss(void)
{
    struct rusage usage;
    memset(&usage, 0, sizeof usage);
    getrusage(RUSAGE_SELF, &usage);
    #if defined(__APPLE__)
    return (uint64_t) usage.ru_maxrss;
    #else
    return (uint64_t) usage.ru_maxrss * 1024U;
    #endif
}
#endif

ISOLINE_TEST_CASE(copyOwnsItsReference)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_foreign_t* const foreign = wasm_foreign_new(store);
    wasm_val_t value;
    wasm_val_t copy;
    REQUIRE(foreign != NULL);
    value.kind = WASM_EXTERNREF;
    value.of.ref = wasm_foreign_as_ref(foreign);
    wasm_val_copy(&copy, &value);
    CHECK(copy.kind == WASM_EXTERNREF);
    /* A new handle to the same object, the copy's own. */
    CHECK(copy.of.ref != NULL && copy.of.ref != value.of.ref);
    CHECK(wasm_ref_same(copy.of.ref, value.of.ref));
    wasm_val_delete(&copy);
    /* Numbers are copied as they are, NaN payloads included. */
    value.kind = WASM_F64;
    value.of.i64 = (int64_t) 0x7FF4000000000001LL;
    wasm_val_copy(&copy, &value);
    CHECK(copy.kind == WASM_F64 && copy.of.i64 == value.of.i64);
    wasm_val_delete(&copy);
    wasm_foreign_delete(foreign);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(deleteLeavesNoReference)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    isoline_val_t value;
    wasm_val_t number;
    memset(&value, 0, sizeof value);
    value.kind = WASM_EXTERNREF;
    value.of.ref = wasm_foreign_as_ref(wasm_foreign_new(store));
    REQUIRE(value.of.ref != NULL);
    isoline_val_delete(&value);
    CHECK(value.of.ref == NULL);
    /* A number, a vector and NULL are nothing to delete. */
    number.kind = WASM_I32;
    number.of.i32 = 7;
    wasm_val_delete(&number);
    CHECK(number.of.i32 == 7);
    memset(&value, 0, sizeof value);
    value.kind = ISOLINE_VALKIND_V128;
    value.of.v128[15] = 0xAB;
    isoline_val_delete(&value);
    CHECK(value.of.v128[15] == 0xAB);
    isoline_val_delete(NULL);
    wasm_val_delete(NULL);
    wasm_val_copy(NULL, NULL);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(isolineValLayout)
{
    /* layout.def holds the rows; here what a binding relies on without them. */
    CHECK(sizeof(isoline_val_t) == 24);
    CHECK(offsetof(isoline_val_t, of) == 8);
    CHECK(sizeof(((isoline_val_t*) 0)->of.v128) == 16);
}

ISOLINE_TEST_CASE(capRefuses)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = c_test_store_with_foreigns(engine, 1000);
    wasm_foreign_t* foreigns[1000];
    wasm_foreign_t* refused = NULL;
    isoline_error_t* error = NULL;
    size_t index = 0;
    uint64_t used = 0;
#if !defined(_WIN32)
    uint64_t const before = c_test_peak_rss();
#endif
    REQUIRE(store != NULL);
    for (index = 0; index < 1000; ++index)
    {
        foreigns[index] = NULL;
        error = isoline_foreign_new(store, NULL, NULL, &foreigns[index]);
        if (error != NULL)
            break;
    }
    CHECK(index == 1000);
    isoline_error_delete(error);
    /* The 1001st is refused, by both families, and nothing is made. */
    error = isoline_foreign_new(store, NULL, NULL, &refused);
    REQUIRE(error != NULL);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_LIMIT_EXCEEDED);
    isoline_error_delete(error);
    CHECK(refused == NULL);
    CHECK(wasm_foreign_new(store) == NULL);
    CHECK(isoline_store_used(store, ISOLINE_LIMIT_FOREIGN_OBJECTS, &used) == NULL);
    CHECK(used == 1000);
#if !defined(_WIN32)
    /* A refusal is small and fast: the cap is checked before anything is allocated for the slot. */
    CHECK(c_test_peak_rss() - before < (uint64_t) 64 * 1024 * 1024);
#endif
    for (index = 0; index < 1000; ++index)
        wasm_foreign_delete(foreigns[index]);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(finalizersInSlotOrder)
{
    static int infos[3] = { 0, 1, 2 };
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_foreign_t* foreign = NULL;
    size_t index = 0;
    c_test_finalized_count = 0;
    for (index = 0; index < 3; ++index)
    {
        REQUIRE(isoline_foreign_new(store, &infos[index], c_test_record, &foreign) == NULL);
        /* The handle may go: the object lives as long as its store. */
        wasm_foreign_delete(foreign);
    }
    CHECK(c_test_finalized_count == 0);
    wasm_store_delete(store);
    CHECK(c_test_finalized_count == 3);
    CHECK(c_test_finalized[0] == 0 && c_test_finalized[1] == 1 && c_test_finalized[2] == 2);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(foreignHostInfoSharedByCopies)
{
    static int info = 42;
    static int other = 43;
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_foreign_t* const foreign = wasm_foreign_new(store);
    wasm_foreign_t* copy = NULL;
    REQUIRE(foreign != NULL);
    c_test_finalized_count = 0;
    wasm_foreign_set_host_info_with_finalizer(foreign, &info, c_test_record);
    copy = wasm_foreign_copy(foreign);
    CHECK(wasm_foreign_get_host_info(copy) == &info);
    CHECK(wasm_ref_get_host_info(wasm_foreign_as_ref_const(copy)) == &info);
    /* Replacing it through the copy finalizes the old once. */
    wasm_ref_set_host_info(wasm_foreign_as_ref(copy), &other);
    CHECK(c_test_finalized_count == 1);
    CHECK(wasm_foreign_get_host_info(foreign) == &other);
    wasm_foreign_delete(copy);
    wasm_foreign_delete(foreign);
    wasm_store_delete(store);
    CHECK(c_test_finalized_count == 1);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(foreignAfterStoreDeleteRefused)
{
    static int info = 7;
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_foreign_t* const foreign = wasm_foreign_new(store);
    REQUIRE(foreign != NULL);
    wasm_store_delete(store);
    CHECK(wasm_foreign_get_host_info(foreign) == NULL);
    c_test_finalized_count = 0;
    /* Nowhere to keep it: finalized at once. */
    wasm_foreign_set_host_info_with_finalizer(foreign, &info, c_test_record);
    CHECK(c_test_finalized_count == 1);
    CHECK(wasm_foreign_same(foreign, foreign));
    wasm_foreign_delete(foreign);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(sameAcrossCopies)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_foreign_t* const first = wasm_foreign_new(store);
    wasm_foreign_t* const second = wasm_foreign_new(store);
    wasm_ref_t* copy = NULL;
    REQUIRE(first != NULL && second != NULL);
    copy = wasm_ref_copy(wasm_foreign_as_ref_const(first));
    REQUIRE(copy != NULL);
    CHECK(wasm_ref_same(copy, wasm_foreign_as_ref_const(first)));
    CHECK(wasm_foreign_same(wasm_ref_as_foreign_const(copy), first));
    CHECK(!wasm_ref_same(copy, wasm_foreign_as_ref_const(second)));
    CHECK(!wasm_foreign_same(first, second));
    CHECK(!wasm_ref_same(copy, NULL) && !wasm_ref_same(NULL, NULL));
    wasm_ref_delete(copy);
    wasm_foreign_delete(second);
    wasm_foreign_delete(first);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(castsGiveTheSameObject)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_foreign_t* const foreign = wasm_foreign_new(store);
    wasm_functype_t* const type = wasm_functype_new_0_0();
    wasm_func_t* func = NULL;
    wasm_ref_t* ref = NULL;
    REQUIRE(foreign != NULL);
    ref = wasm_foreign_as_ref(foreign);
    CHECK(wasm_ref_as_foreign(ref) == foreign);
    /* A cast to what the reference is not gives NULL. */
    CHECK(wasm_ref_as_func(ref) == NULL && wasm_ref_as_trap(ref) == NULL && wasm_ref_as_module(ref) == NULL);
    CHECK(wasm_ref_as_extern(ref) == NULL && wasm_ref_as_instance(ref) == NULL);
    CHECK(wasm_ref_as_global(ref) == NULL && wasm_ref_as_table(ref) == NULL
          && wasm_ref_as_memory(ref) == NULL);
    CHECK(wasm_ref_as_foreign(NULL) == NULL && wasm_foreign_as_ref(NULL) == NULL);
    wasm_functype_delete(type);
    (void) func;
    wasm_foreign_delete(foreign);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(i31RoundTrip)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_ref_t* ref = NULL;
    wasm_ref_t* same = NULL;
    int32_t value = 0;
    REQUIRE(isoline_ref_i31_new(store, -5, &ref) == NULL);
    CHECK(isoline_ref_i31_value(ref, &value) && value == -5);
    /* An i31 is 31 bits: the 32nd is the sign the 31st gives it. */
    REQUIRE(isoline_ref_i31_new(store, 0x7FFFFFFF, &same) == NULL);
    CHECK(isoline_ref_i31_value(same, &value) && value == -1);
    wasm_ref_delete(same);
    REQUIRE(isoline_ref_i31_new(store, -5, &same) == NULL);
    /* Two i31 references of one value are the same, as ref.eq finds them. */
    CHECK(wasm_ref_same(ref, same));
    CHECK(isoline_ref_heap(ref) == ISOLINE_HEAP_I31);
    CHECK(!isoline_ref_i31_value(NULL, &value));
    wasm_ref_delete(same);
    wasm_ref_delete(ref);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(refHeapNamesTheReferent)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_foreign_t* const foreign = wasm_foreign_new(store);
    REQUIRE(foreign != NULL);
    CHECK(isoline_ref_heap(wasm_foreign_as_ref_const(foreign)) == ISOLINE_HEAP_EXTERN);
    CHECK(isoline_ref_heap(NULL) == ISOLINE_HEAP_NOT_REFERENCE);
    wasm_foreign_delete(foreign);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(nullRefused)
{
    wasm_ref_t* ref = NULL;
    wasm_foreign_t* foreign = NULL;
    CHECK(wasm_foreign_new(NULL) == NULL);
    CHECK(c_test_code_of(isoline_foreign_new(NULL, NULL, NULL, &foreign)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_ref_i31_new(NULL, 1, &ref)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(wasm_ref_copy(NULL) == NULL && wasm_foreign_copy(NULL) == NULL);
    CHECK(wasm_ref_get_host_info(NULL) == NULL);
    wasm_ref_delete(NULL);
    wasm_foreign_delete(NULL);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
