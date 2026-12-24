/* SPDX-License-Identifier: Apache-2.0 */
/* Functions and traps as a C program sees them, through the shared library: host functions with and without
 * an environment, calls of every value, a host function's trap handed back as the same object, a host trap's
 * subject kept, finalizers run once with the store, refused types and values, the exception nobody caught,
 * the growths a call was refused, a memory grown inside a host function seen by the guest on every engine,
 * and a store deleted inside its own host function. */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <isoline/c/isoline.h>

#define C_TEST_SUITE "func"
#define C_TEST_CALL_CASES(X) \
    X(helloCallback) X(isolineCallbackAndCaller) X(typeAndArity) X(v128ThroughWasmHIsArgumentMismatch)
#define C_TEST_TRAP_CASES(X)             \
    X(hostTrapMessageReachesCaller)      \
    X(hostTrapSubjectPreserved)          \
    X(wrongResultKindIsHostFailure)      \
    X(uncaughtExceptionPayload)          \
    X(uncaughtExceptionReferencePayload) \
    X(resultUnavailableAfterTheGuestRan) X(refusedGrowthReported) X(trapsAreObjects) X(callErrorHoldsTheTrap)
#define C_TEST_LIFE_CASES(X)          \
    X(finalizerRunsOnceAtStoreDelete) \
    X(concreteHostTypeRefused)        \
    X(growInsideCallbackSeenByGuest) X(deleteInsideCallbackIsDeferred) X(nullArgumentsRefused)
#define C_TEST_CASES(X) C_TEST_CALL_CASES(X) C_TEST_TRAP_CASES(X) C_TEST_LIFE_CASES(X)
#include "IsolineCTest.h"

/* (module (import "h" "f" (func $f (param i32) (result i32))) (func (export "run") (param i32) (result i32)
 * local.get 0 call $f)) */
static uint8_t const c_test_hello[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x06, 0x01, 0x60, 0x01, 0x7f, 0x01, 0x7f,
    0x02, 0x07, 0x01, 0x01, 0x68, 0x01, 0x66, 0x00, 0x00, 0x03, 0x02, 0x01, 0x00, 0x07, 0x07, 0x01,
    0x03, 0x72, 0x75, 0x6e, 0x00, 0x01, 0x0a, 0x08, 0x01, 0x06, 0x00, 0x20, 0x00, 0x10, 0x00, 0x0b,
};

/* (module (import "h" "f" (func $f)) (func (export "run") call $f)) */
static uint8_t const c_test_calls[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x04, 0x01, 0x60, 0x00, 0x00, 0x02,
    0x07, 0x01, 0x01, 0x68, 0x01, 0x66, 0x00, 0x00, 0x03, 0x02, 0x01, 0x00, 0x07, 0x07, 0x01,
    0x03, 0x72, 0x75, 0x6e, 0x00, 0x01, 0x0a, 0x06, 0x01, 0x04, 0x00, 0x10, 0x00, 0x0b,
};

/* (module (import "h" "grow" (func $g)) (memory (export "m") 1) (func (export "run") (result i32) call $g
 * i32.const 65536 i32.const 42 i32.store i32.const 65536 i32.load)) */
static uint8_t const c_test_grow[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x02, 0x60, 0x00, 0x00, 0x60, 0x00,
    0x01, 0x7f, 0x02, 0x0a, 0x01, 0x01, 0x68, 0x04, 0x67, 0x72, 0x6f, 0x77, 0x00, 0x00, 0x03, 0x02,
    0x01, 0x01, 0x05, 0x03, 0x01, 0x00, 0x01, 0x07, 0x0b, 0x02, 0x01, 0x6d, 0x02, 0x00, 0x03, 0x72,
    0x75, 0x6e, 0x00, 0x01, 0x0a, 0x16, 0x01, 0x14, 0x00, 0x10, 0x00, 0x41, 0x80, 0x80, 0x04, 0x41,
    0x2a, 0x36, 0x02, 0x00, 0x41, 0x80, 0x80, 0x04, 0x28, 0x02, 0x00, 0x0b,
};

/* (module (tag $t (param i32 i64)) (func (export "run") i32.const 7 i64.const -2 throw $t)) */
static uint8_t const c_test_throw[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x09, 0x02, 0x60, 0x02, 0x7f, 0x7e, 0x00, 0x60,
    0x00, 0x00, 0x03, 0x02, 0x01, 0x01, 0x0d, 0x03, 0x01, 0x00, 0x00, 0x07, 0x07, 0x01, 0x03, 0x72, 0x75,
    0x6e, 0x00, 0x00, 0x0a, 0x0a, 0x01, 0x08, 0x00, 0x41, 0x07, 0x42, 0x7e, 0x08, 0x00, 0x0b,
};

/* (module (type $s (struct (field i32))) (tag $t (param (ref null $s) exnref)) (tag $inner)
 *         (func (export "run") (local $e exnref)
 *           (block $h (result exnref) (try_table (catch_all_ref $h) (throw $inner)) unreachable)
 *           local.set $e (throw $t (struct.new $s (i32.const 7)) (local.get $e)))) */
static uint8_t const c_test_throw_references[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x0e, 0x03, 0x5f, 0x01, 0x7f, 0x00,
    0x60, 0x02, 0x63, 0x00, 0x69, 0x00, 0x60, 0x00, 0x00, 0x03, 0x02, 0x01, 0x02, 0x0d, 0x05,
    0x02, 0x00, 0x01, 0x00, 0x02, 0x07, 0x07, 0x01, 0x03, 0x72, 0x75, 0x6e, 0x00, 0x00, 0x0a,
    0x1d, 0x01, 0x1b, 0x01, 0x01, 0x69, 0x02, 0x69, 0x1f, 0x40, 0x01, 0x03, 0x00, 0x08, 0x01,
    0x0b, 0x00, 0x0b, 0x21, 0x00, 0x41, 0x07, 0xfb, 0x00, 0x00, 0x20, 0x00, 0x08, 0x00, 0x0b,
};

/* (module (type $s (struct)) (func (export "make") (result (ref null $s)) struct.new $s)) */
static uint8_t const c_test_make_struct[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x02, 0x5f, 0x00, 0x60,
    0x00, 0x01, 0x63, 0x00, 0x03, 0x02, 0x01, 0x01, 0x07, 0x08, 0x01, 0x04, 0x6d, 0x61,
    0x6b, 0x65, 0x00, 0x00, 0x0a, 0x07, 0x01, 0x05, 0x00, 0xfb, 0x00, 0x00, 0x0b,
};

/* (module (memory 1 1) (func (export "run") i32.const 1 memory.grow drop unreachable)) */
static uint8_t const c_test_refuse[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x04, 0x01, 0x60, 0x00, 0x00, 0x03,
    0x02, 0x01, 0x00, 0x05, 0x04, 0x01, 0x01, 0x01, 0x01, 0x07, 0x07, 0x01, 0x03, 0x72, 0x75,
    0x6e, 0x00, 0x00, 0x0a, 0x0a, 0x01, 0x08, 0x00, 0x41, 0x01, 0x40, 0x00, 0x1a, 0x00, 0x0b,
};

/* (module (func (export "v") (param v128) (result v128) local.get 0)) */
static uint8_t const c_test_v128[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x06, 0x01, 0x60,
    0x01, 0x7b, 0x01, 0x7b, 0x03, 0x02, 0x01, 0x00, 0x07, 0x05, 0x01, 0x01,
    0x76, 0x00, 0x00, 0x0a, 0x06, 0x01, 0x04, 0x00, 0x20, 0x00, 0x0b,
};

/* (module (import "h" "f" (func $f (result i32))) (func (export "run") (result i32) call $f)) */
static uint8_t const c_test_result[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7f,
    0x02, 0x07, 0x01, 0x01, 0x68, 0x01, 0x66, 0x00, 0x00, 0x03, 0x02, 0x01, 0x00, 0x07, 0x07,
    0x01, 0x03, 0x72, 0x75, 0x6e, 0x00, 0x01, 0x0a, 0x06, 0x01, 0x04, 0x00, 0x10, 0x00, 0x0b,
};
/* (module (type $t (func)) (import "h" "f" (func (param (ref null $t))))) */
static uint8_t const c_test_concrete[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x09, 0x02, 0x60, 0x00, 0x00,
    0x60, 0x01, 0x63, 0x00, 0x00, 0x02, 0x07, 0x01, 0x01, 0x68, 0x01, 0x66, 0x00, 0x01,
};

/* The code of @p error, which it deletes. */
static isoline_error_code_t c_test_code_of(isoline_error_t* error)
{
    isoline_error_code_t const code = isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/* What a test holds: an engine, a store, a module and an instance of it. */
struct c_test_world
{
    wasm_engine_t* engine;
    wasm_store_t* store;
    wasm_module_t* module;
    wasm_instance_t* instance;
    wasm_extern_vec_t exports;
};

/* An engine running @p engine; NULL when it is not available here. */
static wasm_engine_t* c_test_engine(isoline_execution_engine_t engine)
{
    isoline_engine_options_t* options = NULL;
    wasm_engine_t* made = NULL;
    isoline_error_t* error = isoline_engine_availability(engine);
    if (error != NULL)
    {
        isoline_error_delete(error);
        return NULL;
    }
    error = isoline_engine_options_new(&options);
    if (error == NULL)
        error = isoline_engine_options_set_engine(options, engine);
    if (error == NULL)
        error = isoline_engine_new(options, &made);
    isoline_error_delete(error);
    isoline_engine_options_delete(options);
    return made;
}

/* A world of @p engine (NULL: the default) whose store loads @p bytes; its instance is made by
 * c_test_instantiate(). */
static int c_test_world_new(struct c_test_world* world,
                            wasm_engine_t* engine,
                            uint8_t const* bytes,
                            size_t size)
{
    memset(world, 0, sizeof *world);
    world->engine = engine != NULL ? engine : wasm_engine_new();
    world->store = wasm_store_new(world->engine);
    isoline_error_delete(isoline_module_new(world->engine, bytes, size, &world->module));
    return world->store != NULL && world->module != NULL;
}

/* Instantiates the world's module with @p imports. */
static int c_test_instantiate(struct c_test_world* world, wasm_extern_t const* const* imports, size_t count)
{
    wasm_trap_t* trap = NULL;
    isoline_error_t* const error =
        isoline_instance_new(world->store, world->module, imports, count, &world->instance, &trap);
    int const made = error == NULL && trap == NULL && world->instance != NULL;
    isoline_error_delete(error);
    wasm_trap_delete(trap);
    if (made)
        wasm_instance_exports(world->instance, &world->exports);
    return made;
}

/* The world's export @p index as a function. */
static wasm_func_t* c_test_export(struct c_test_world* world, size_t index)
{
    return index < world->exports.size ? wasm_extern_as_func(world->exports.data[index]) : NULL;
}

/* Deletes the world, its store unless @p storeGone. */
static void c_test_world_delete(struct c_test_world* world, int storeGone)
{
    wasm_extern_vec_delete(&world->exports);
    wasm_instance_delete(world->instance);
    wasm_module_delete(world->module);
    if (!storeGone)
        wasm_store_delete(world->store);
    wasm_engine_delete(world->engine);
}

/* A function type of @p params i32 parameters and @p results i32 results. */
static wasm_functype_t* c_test_i32_type(size_t params, size_t results)
{
    if (params == 1 && results == 1)
        return wasm_functype_new_1_1(wasm_valtype_new_i32(), wasm_valtype_new_i32());
    if (params == 0 && results == 1)
        return wasm_functype_new_0_1(wasm_valtype_new_i32());
    return wasm_functype_new_0_0();
}

/* What the callbacks below were given, and what they give back. */
static wasm_store_t* c_test_store;
static wasm_trap_t* c_test_trap;
static wasm_memory_t* c_test_memory;
static size_t c_test_finalized;
static size_t c_test_invocations;

static wasm_trap_t* c_test_add_one(wasm_val_vec_t const* args, wasm_val_vec_t* results)
{
    ++c_test_invocations;
    results->data[0].kind = WASM_I32;
    results->data[0].of.i32 = args->data[0].of.i32 + 1;
    return NULL;
}

static wasm_trap_t* c_test_boom(wasm_val_vec_t const* args, wasm_val_vec_t* results)
{
    wasm_message_t message;
    (void) args;
    (void) results;
    wasm_name_new_from_string_nt(&message, "boom");
    c_test_trap = wasm_trap_new(c_test_store, &message);
    wasm_byte_vec_delete(&message);
    return c_test_trap;
}

static wasm_trap_t* c_test_exit(wasm_val_vec_t const* args, wasm_val_vec_t* results)
{
    (void) args;
    (void) results;
    c_test_trap = isoline_trap_new_host_trap(c_test_store, 42);
    return c_test_trap;
}

static wasm_trap_t* c_test_wrong_kind(wasm_val_vec_t const* args, wasm_val_vec_t* results)
{
    (void) args;
    results->data[0].kind = WASM_I64;
    results->data[0].of.i64 = 1;
    return NULL;
}

static wasm_trap_t* c_test_nothing(void* env, wasm_val_vec_t const* args, wasm_val_vec_t* results)
{
    (void) env;
    (void) args;
    (void) results;
    return NULL;
}

static void c_test_finalize(void* env)
{
    (void) env;
    ++c_test_finalized;
}

static void ISOLINE_CALL c_test_isoline_finalize(void* env)
{
    (void) env;
    ++c_test_finalized;
}

static wasm_trap_t* ISOLINE_CALL c_test_isoline_add(void* context,
                                                    isoline_caller_t* caller,
                                                    isoline_val_t const* arguments,
                                                    size_t argumentCount,
                                                    isoline_val_t* results,
                                                    size_t resultCount)
{
    uint8_t* data = NULL;
    size_t size = 0;
    isoline_error_t* const error = isoline_caller_memory(caller, 0, &data, &size);
    /* The caller here is a module of no memory. */
    if (error != NULL && isoline_error_code(error) == ISOLINE_ERROR_OUT_OF_BOUNDS)
        ++c_test_invocations;
    isoline_error_delete(error);
    (void) data;
    (void) size;
    if (argumentCount == 1 && resultCount == 1 && results[0].kind == WASM_I32)
        results[0].of.i32 = arguments[0].of.i32 + *(int32_t*) context;
    return NULL;
}

static wasm_trap_t* ISOLINE_CALL c_test_grow_memory(void* context,
                                                    isoline_caller_t* caller,
                                                    isoline_val_t const* arguments,
                                                    size_t argumentCount,
                                                    isoline_val_t* results,
                                                    size_t resultCount)
{
    uint8_t* data = NULL;
    size_t size = 0;
    (void) context;
    (void) arguments;
    (void) argumentCount;
    (void) results;
    (void) resultCount;
    isoline_error_delete(isoline_memory_grow(c_test_memory, 1, NULL));
    /* The caller's memory, refetched after the grow, has the new page. */
    if (isoline_caller_memory(caller, 0, &data, &size) == NULL && size == 2 * 65536)
        ++c_test_invocations;
    return NULL;
}

static wasm_trap_t* c_test_delete_store(wasm_val_vec_t const* args, wasm_val_vec_t* results)
{
    wasm_limits_t const limits = { 1, wasm_limits_max_default };
    wasm_memorytype_t* const type = wasm_memorytype_new(&limits);
    (void) args;
    (void) results;
    wasm_store_delete(c_test_store);
    /* The store is gone for every later call: its own memory is refused. */
    if (wasm_memory_size(c_test_memory) == 0 && c_test_finalized == 0)
        ++c_test_invocations;
    wasm_memorytype_delete(type);
    return NULL;
}

ISOLINE_TEST_CASE(helloCallback)
{
    struct c_test_world world;
    wasm_functype_t* const type = c_test_i32_type(1, 1);
    wasm_func_t* host = NULL;
    wasm_val_t args[1];
    wasm_val_t results[1];
    wasm_val_vec_t argVector;
    wasm_val_vec_t resultVector;
    wasm_extern_t const* imports[1];
    REQUIRE(c_test_world_new(&world, NULL, c_test_hello, sizeof c_test_hello));
    host = wasm_func_new(world.store, type, c_test_add_one);
    REQUIRE(host != NULL);
    imports[0] = wasm_func_as_extern_const(host);
    REQUIRE(c_test_instantiate(&world, imports, 1));
    args[0].kind = WASM_I32;
    args[0].of.i32 = 41;
    results[0].kind = WASM_I32;
    results[0].of.i32 = 0;
    argVector.size = 1;
    argVector.data = args;
    resultVector.size = 1;
    resultVector.data = results;
    c_test_invocations = 0;
    CHECK(wasm_func_call(c_test_export(&world, 0), &argVector, &resultVector) == NULL);
    CHECK(results[0].kind == WASM_I32 && results[0].of.i32 == 42);
    CHECK(c_test_invocations == 1);
    /* The host function called directly, too. */
    CHECK(wasm_func_call(host, &argVector, &resultVector) == NULL);
    CHECK(results[0].of.i32 == 42);
    wasm_func_delete(host);
    wasm_functype_delete(type);
    c_test_world_delete(&world, 0);
}

ISOLINE_TEST_CASE(isolineCallbackAndCaller)
{
    static int32_t add = 2;
    struct c_test_world world;
    wasm_functype_t* const type = c_test_i32_type(1, 1);
    wasm_func_t* host = NULL;
    isoline_val_t argument;
    isoline_val_t result;
    wasm_extern_t const* imports[1];
    REQUIRE(c_test_world_new(&world, NULL, c_test_hello, sizeof c_test_hello));
    REQUIRE(isoline_func_new(world.store, type, c_test_isoline_add, &add, NULL, &host) == NULL);
    imports[0] = wasm_func_as_extern_const(host);
    REQUIRE(c_test_instantiate(&world, imports, 1));
    memset(&argument, 0, sizeof argument);
    memset(&result, 0, sizeof result);
    argument.kind = WASM_I32;
    argument.of.i32 = 40;
    c_test_invocations = 0;
    CHECK(isoline_func_call(c_test_export(&world, 0), &argument, 1, &result, 1, NULL) == NULL);
    CHECK(result.kind == WASM_I32 && result.of.i32 == 42);
    CHECK(c_test_invocations == 1);
    /* A count not the function's, and a value not of its kind, are refused before the guest runs. */
    CHECK(c_test_code_of(isoline_func_call(c_test_export(&world, 0), &argument, 1, &result, 0, NULL))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    argument.kind = WASM_I64;
    CHECK(c_test_code_of(isoline_func_call(c_test_export(&world, 0), &argument, 1, &result, 1, NULL))
          == ISOLINE_ERROR_VALUE_MISMATCH);
    CHECK(c_test_invocations == 1);
    wasm_func_delete(host);
    wasm_functype_delete(type);
    c_test_world_delete(&world, 0);
}

ISOLINE_TEST_CASE(typeAndArity)
{
    struct c_test_world world;
    wasm_functype_t* const type = c_test_i32_type(1, 1);
    wasm_func_t* host = NULL;
    wasm_functype_t* read = NULL;
    REQUIRE(c_test_world_new(&world, NULL, c_test_hello, sizeof c_test_hello));
    host = wasm_func_new(world.store, type, c_test_add_one);
    REQUIRE(host != NULL);
    CHECK(wasm_func_param_arity(host) == 1 && wasm_func_result_arity(host) == 1);
    read = wasm_func_type(host);
    REQUIRE(read != NULL);
    CHECK(wasm_functype_params(read)->size == 1);
    CHECK(wasm_valtype_kind(wasm_functype_results(read)->data[0]) == WASM_I32);
    wasm_functype_delete(read);
    CHECK(wasm_func_param_arity(NULL) == 0 && wasm_func_type(NULL) == NULL);
    wasm_store_delete(world.store);
    world.store = NULL;
    /* A function of a deleted store has nothing to say. */
    CHECK(wasm_func_type(host) == NULL && wasm_func_result_arity(host) == 0);
    wasm_func_delete(host);
    wasm_functype_delete(type);
    c_test_world_delete(&world, 1);
}

ISOLINE_TEST_CASE(v128ThroughWasmHIsArgumentMismatch)
{
    struct c_test_world world;
    wasm_val_t args[1];
    wasm_val_t results[1];
    wasm_val_vec_t argVector;
    wasm_val_vec_t resultVector;
    wasm_trap_t* trap = NULL;
    wasm_message_t message;
    isoline_val_t vector;
    isoline_val_t back;
    size_t index = 0;
    REQUIRE(c_test_world_new(&world, NULL, c_test_v128, sizeof c_test_v128));
    REQUIRE(c_test_instantiate(&world, NULL, 0));
    memset(args, 0, sizeof args);
    memset(results, 0, sizeof results);
    args[0].kind = ISOLINE_VALKIND_V128;
    argVector.size = 1;
    argVector.data = args;
    resultVector.size = 1;
    resultVector.data = results;
    /* Where Wasmtime aborts, a trap says why. */
    trap = wasm_func_call(c_test_export(&world, 0), &argVector, &resultVector);
    REQUIRE(trap != NULL);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_ARGUMENT_MISMATCH);
    wasm_trap_message(trap, &message);
    CHECK(strstr(message.data, "isoline_func_call") != NULL);
    wasm_byte_vec_delete(&message);
    wasm_trap_delete(trap);
    /* isoline_func_call() takes and gives it. */
    memset(&vector, 0, sizeof vector);
    memset(&back, 0, sizeof back);
    vector.kind = ISOLINE_VALKIND_V128;
    for (index = 0; index < 16; ++index)
        vector.of.v128[index] = (uint8_t) (index * 3U);
    CHECK(isoline_func_call(c_test_export(&world, 0), &vector, 1, &back, 1, NULL) == NULL);
    CHECK(back.kind == ISOLINE_VALKIND_V128 && memcmp(back.of.v128, vector.of.v128, 16) == 0);
    c_test_world_delete(&world, 0);
}

ISOLINE_TEST_CASE(hostTrapMessageReachesCaller)
{
    struct c_test_world world;
    wasm_functype_t* const type = c_test_i32_type(0, 0);
    wasm_func_t* host = NULL;
    wasm_extern_t const* imports[1];
    wasm_val_vec_t none = WASM_EMPTY_VEC;
    wasm_trap_t* trap = NULL;
    wasm_message_t message;
    REQUIRE(c_test_world_new(&world, NULL, c_test_calls, sizeof c_test_calls));
    c_test_store = world.store;
    host = wasm_func_new(world.store, type, c_test_boom);
    REQUIRE(host != NULL);
    imports[0] = wasm_func_as_extern_const(host);
    REQUIRE(c_test_instantiate(&world, imports, 1));
    trap = wasm_func_call(c_test_export(&world, 0), &none, &none);
    /* The same object the callback returned, its message intact. */
    REQUIRE(trap != NULL);
    CHECK(trap == c_test_trap);
    wasm_trap_message(trap, &message);
    CHECK(message.size == 5 && strcmp(message.data, "boom") == 0);
    wasm_byte_vec_delete(&message);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_HOST_FAILURE);
    wasm_trap_delete(trap);
    wasm_func_delete(host);
    wasm_functype_delete(type);
    c_test_world_delete(&world, 0);
}

ISOLINE_TEST_CASE(hostTrapSubjectPreserved)
{
    isoline_execution_engine_t const engines[3] = { ISOLINE_EXECUTION_ENGINE_REFERENCE,
                                                    ISOLINE_EXECUTION_ENGINE_INTERPRETER,
                                                    ISOLINE_EXECUTION_ENGINE_COMPILED };
    size_t index = 0;
    for (index = 0; index < 3; ++index)
    {
        struct c_test_world world;
        wasm_engine_t* const engine = c_test_engine(engines[index]);
        wasm_functype_t* type = NULL;
        wasm_func_t* host = NULL;
        wasm_extern_t const* imports[1];
        wasm_trap_t* trap = NULL;
        isoline_trap_code_t code = 0;
        uint32_t subject = 0;
        if (engine == NULL)
            continue;
        type = c_test_i32_type(0, 0);
        REQUIRE(c_test_world_new(&world, engine, c_test_calls, sizeof c_test_calls));
        c_test_store = world.store;
        host = wasm_func_new(world.store, type, c_test_exit);
        imports[0] = wasm_func_as_extern_const(host);
        REQUIRE(c_test_instantiate(&world, imports, 1));
        CHECK(isoline_func_call(c_test_export(&world, 0), NULL, 0, NULL, 0, &trap) == NULL);
        REQUIRE(trap != NULL);
        CHECK(trap == c_test_trap);
        CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_TRAP);
        CHECK(isoline_trap_code(trap, &code, &subject));
        CHECK(code == ISOLINE_TRAP_HOST_TRAP && subject == 42);
        wasm_trap_delete(trap);
        wasm_func_delete(host);
        wasm_functype_delete(type);
        c_test_world_delete(&world, 0);
    }
}

ISOLINE_TEST_CASE(wrongResultKindIsHostFailure)
{
    struct c_test_world world;
    wasm_functype_t* const type = c_test_i32_type(0, 1);
    wasm_func_t* host = NULL;
    wasm_extern_t const* imports[1];
    wasm_val_t results[1];
    wasm_val_vec_t none = WASM_EMPTY_VEC;
    wasm_val_vec_t resultVector;
    wasm_trap_t* trap = NULL;
    REQUIRE(c_test_world_new(&world, NULL, c_test_result, sizeof c_test_result));
    host = wasm_func_new(world.store, type, c_test_wrong_kind);
    imports[0] = wasm_func_as_extern_const(host);
    REQUIRE(c_test_instantiate(&world, imports, 1));
    memset(results, 0, sizeof results);
    resultVector.size = 1;
    resultVector.data = results;
    trap = wasm_func_call(c_test_export(&world, 0), &none, &resultVector);
    REQUIRE(trap != NULL);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_HOST_FAILURE);
    CHECK(!isoline_trap_code(trap, NULL, NULL));
    wasm_trap_delete(trap);
    /* A result count not the function's is wasm.h's argument mismatch. */
    trap = wasm_func_call(c_test_export(&world, 0), &none, &none);
    REQUIRE(trap != NULL);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_ARGUMENT_MISMATCH);
    wasm_trap_delete(trap);
    wasm_func_delete(host);
    wasm_functype_delete(type);
    c_test_world_delete(&world, 0);
}

ISOLINE_TEST_CASE(uncaughtExceptionPayload)
{
    struct c_test_world world;
    wasm_trap_t* trap = NULL;
    isoline_val_t payload[2];
    size_t count = 0;
    uint32_t tag = 0;
    REQUIRE(c_test_world_new(&world, NULL, c_test_throw, sizeof c_test_throw));
    REQUIRE(c_test_instantiate(&world, NULL, 0));
    CHECK(isoline_func_call(c_test_export(&world, 0), NULL, 0, NULL, 0, &trap) == NULL);
    REQUIRE(trap != NULL);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_UNCAUGHT_EXCEPTION);
    memset(payload, 0, sizeof payload);
    REQUIRE(isoline_trap_exception(trap, &tag, payload, 2, &count));
    CHECK(count == 2);
    CHECK(payload[0].kind == WASM_I32 && payload[0].of.i32 == 7);
    CHECK(payload[1].kind == WASM_I64 && payload[1].of.i64 == -2);
    /* Less room than values: the count says how many it carries. */
    CHECK(isoline_trap_exception(trap, NULL, NULL, 0, &count) && count == 2);
    wasm_trap_delete(trap);
    c_test_world_delete(&world, 0);
}

ISOLINE_TEST_CASE(uncaughtExceptionReferencePayload)
{
    struct c_test_world world;
    wasm_trap_t* trap = NULL;
    isoline_val_t payload[2];
    size_t count = 0;
    REQUIRE(c_test_world_new(&world, NULL, c_test_throw_references, sizeof c_test_throw_references));
    REQUIRE(c_test_instantiate(&world, NULL, 0));
    CHECK(isoline_func_call(c_test_export(&world, 0), NULL, 0, NULL, 0, &trap) == NULL);
    REQUIRE(trap != NULL);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_UNCAUGHT_EXCEPTION);
    /* A GC object and an exception the guest threw live as long as the trap: the call's own handles are gone
     * by now, and both read back as what they are, twice. */
    for (int round = 0; round < 2; ++round)
    {
        memset(payload, 0, sizeof payload);
        REQUIRE(isoline_trap_exception(trap, NULL, payload, 2, &count));
        CHECK(count == 2);
        CHECK(payload[0].kind == ISOLINE_VALKIND_ANYREF && payload[0].of.ref != NULL);
        CHECK(isoline_ref_heap(payload[0].of.ref) == ISOLINE_HEAP_STRUCT);
        CHECK(payload[1].kind == ISOLINE_VALKIND_EXNREF && payload[1].of.ref != NULL);
        CHECK(isoline_ref_heap(payload[1].of.ref) == ISOLINE_HEAP_EXN);
        isoline_val_delete(&payload[0]);
        isoline_val_delete(&payload[1]);
    }
    wasm_trap_delete(trap);
    c_test_world_delete(&world, 0);
}

ISOLINE_TEST_CASE(resultUnavailableAfterTheGuestRan)
{
    struct c_test_world world;
    isoline_store_options_t* options = NULL;
    isoline_val_t result;
    isoline_error_t* error = NULL;
    REQUIRE(c_test_world_new(&world, NULL, c_test_make_struct, sizeof c_test_make_struct));
    /* A store that lets the host hold one GC reference, which the call's own handle of its result takes: the
     * guest's struct cannot be handed over. */
    wasm_store_delete(world.store);
    world.store = NULL;
    REQUIRE(isoline_store_options_new(&options) == NULL);
    REQUIRE(isoline_store_options_set_limit(options, ISOLINE_LIMIT_HOST_ROOTS, 1) == NULL);
    REQUIRE(isoline_store_new(world.engine, options, &world.store) == NULL);
    isoline_store_options_delete(options);
    REQUIRE(c_test_instantiate(&world, NULL, 0));
    memset(&result, 0, sizeof result);
    /* The guest ran to its end; the error says so, not that the call was refused, and its cause says why. */
    error = isoline_func_call(c_test_export(&world, 0), NULL, 0, &result, 1, NULL);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_RESULT_UNAVAILABLE);
    CHECK(isoline_error_code(isoline_error_cause(error)) == ISOLINE_ERROR_LIMIT_EXCEEDED);
    CHECK(result.of.ref == NULL);
    isoline_error_delete(error);
    c_test_world_delete(&world, 0);
}

ISOLINE_TEST_CASE(refusedGrowthReported)
{
    struct c_test_world world;
    wasm_trap_t* trap = NULL;
    isoline_refusal_t memory = 0xFF;
    isoline_refusal_t table = 0xFF;
    isoline_trap_code_t code = 0;
    REQUIRE(c_test_world_new(&world, NULL, c_test_refuse, sizeof c_test_refuse));
    REQUIRE(c_test_instantiate(&world, NULL, 0));
    CHECK(isoline_func_call(c_test_export(&world, 0), NULL, 0, NULL, 0, &trap) == NULL);
    REQUIRE(trap != NULL);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_TRAP);
    CHECK(isoline_trap_code(trap, &code, NULL) && code == ISOLINE_TRAP_UNREACHABLE);
    /* Why the guest gave up: its memory.grow was refused, past the type's maximum. */
    CHECK(isoline_trap_refused_growth(trap, &memory, &table));
    CHECK(memory == ISOLINE_REFUSAL_TYPE_MAXIMUM);
    CHECK(table == 0xFF);
    wasm_trap_delete(trap);
    c_test_world_delete(&world, 0);
}

ISOLINE_TEST_CASE(trapsAreObjects)
{
    static int info = 1;
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_message_t message;
    wasm_trap_t* trap = NULL;
    wasm_trap_t* copy = NULL;
    wasm_frame_vec_t trace;
    wasm_name_new_from_string_nt(&message, "x");
    trap = wasm_trap_new(store, &message);
    wasm_byte_vec_delete(&message);
    REQUIRE(trap != NULL);
    copy = wasm_trap_copy(trap);
    CHECK(wasm_trap_same(trap, copy) && wasm_ref_same(wasm_trap_as_ref(trap), wasm_trap_as_ref(copy)));
    /* Host info is each object's own, as a module's. */
    c_test_finalized = 0;
    wasm_trap_set_host_info_with_finalizer(trap, &info, c_test_finalize);
    CHECK(wasm_trap_get_host_info(trap) == &info && wasm_trap_get_host_info(copy) == NULL);
    /* No backtraces: no origin, an empty trace. */
    CHECK(wasm_trap_origin(trap) == NULL);
    wasm_trap_trace(trap, &trace);
    CHECK(trace.size == 0);
    wasm_frame_vec_delete(&trace);
    CHECK(wasm_frame_func_index(NULL) == 0 && wasm_frame_instance(NULL) == NULL
          && wasm_frame_copy(NULL) == NULL);
    wasm_trap_delete(trap);
    CHECK(c_test_finalized == 1);
    wasm_trap_delete(copy);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(callErrorHoldsTheTrap)
{
    struct c_test_world world;
    wasm_trap_t const* held = NULL;
    isoline_error_t* error = NULL;
    REQUIRE(c_test_world_new(&world, NULL, c_test_refuse, sizeof c_test_refuse));
    REQUIRE(c_test_instantiate(&world, NULL, 0));
    /* With no trap to take, a call that ended abruptly is an error of code CALL holding it. */
    error = isoline_func_call(c_test_export(&world, 0), NULL, 0, NULL, 0, NULL);
    REQUIRE(error != NULL);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_CALL);
    REQUIRE(isoline_error_trap(error, &held));
    CHECK(isoline_trap_failure(held) == ISOLINE_CALL_FAILURE_TRAP);
    isoline_error_delete(error);
    c_test_world_delete(&world, 0);
}

ISOLINE_TEST_CASE(finalizerRunsOnceAtStoreDelete)
{
    static int env = 5;
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_functype_t* const type = c_test_i32_type(0, 0);
    wasm_func_t* withEnv = NULL;
    wasm_func_t* isolines = NULL;
    c_test_finalized = 0;
    withEnv = wasm_func_new_with_env(store, type, c_test_nothing, &env, c_test_finalize);
    REQUIRE(withEnv != NULL);
    REQUIRE(isoline_func_new(store, type, c_test_isoline_add, &env, c_test_isoline_finalize, &isolines)
            == NULL);
    /* The handles may go: the functions live as long as the store. */
    wasm_func_delete(withEnv);
    wasm_func_delete(isolines);
    CHECK(c_test_finalized == 0);
    wasm_store_delete(store);
    CHECK(c_test_finalized == 2);
    /* No function made: the finalizer runs at once. */
    CHECK(wasm_func_new_with_env(NULL, type, c_test_nothing, &env, c_test_finalize) == NULL);
    CHECK(c_test_finalized == 3);
    wasm_functype_delete(type);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(concreteHostTypeRefused)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_module_t* module = NULL;
    wasm_importtype_vec_t imports;
    wasm_func_t* host = NULL;
    isoline_error_t* error = NULL;
    REQUIRE(isoline_module_new(engine, c_test_concrete, sizeof c_test_concrete, &module) == NULL);
    wasm_module_imports(module, &imports);
    REQUIRE(imports.size == 1);
    /* The import's type names the module's type index: no host function may have it. */
    error = isoline_func_new(store,
                             wasm_externtype_as_functype_const(wasm_importtype_type(imports.data[0])),
                             c_test_isoline_add,
                             NULL,
                             NULL,
                             &host);
    REQUIRE(error != NULL);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(isoline_error_detail(error) == ISOLINE_INVALID_TYPE_CONCRETE_TYPE_INDEX);
    CHECK(host == NULL);
    isoline_error_delete(error);
    CHECK(wasm_func_new(
              store, wasm_externtype_as_functype_const(wasm_importtype_type(imports.data[0])), c_test_add_one)
          == NULL);
    wasm_importtype_vec_delete(&imports);
    wasm_module_delete(module);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(growInsideCallbackSeenByGuest)
{
    isoline_execution_engine_t const engines[3] = { ISOLINE_EXECUTION_ENGINE_REFERENCE,
                                                    ISOLINE_EXECUTION_ENGINE_INTERPRETER,
                                                    ISOLINE_EXECUTION_ENGINE_COMPILED };
    size_t index = 0;
    size_t ran = 0;
    for (index = 0; index < 3; ++index)
    {
        struct c_test_world world;
        wasm_engine_t* const engine = c_test_engine(engines[index]);
        wasm_functype_t* type = NULL;
        wasm_func_t* host = NULL;
        wasm_extern_t const* imports[1];
        isoline_val_t result;
        if (engine == NULL)
            continue;
        ++ran;
        type = c_test_i32_type(0, 0);
        REQUIRE(c_test_world_new(&world, engine, c_test_grow, sizeof c_test_grow));
        REQUIRE(isoline_func_new(world.store, type, c_test_grow_memory, NULL, NULL, &host) == NULL);
        imports[0] = wasm_func_as_extern_const(host);
        REQUIRE(c_test_instantiate(&world, imports, 1));
        c_test_memory = wasm_extern_as_memory(world.exports.data[0]);
        memset(&result, 0, sizeof result);
        c_test_invocations = 0;
        /* The callback grows the memory; the guest then stores to the new page and reads it back. */
        CHECK(isoline_func_call(c_test_export(&world, 1), NULL, 0, &result, 1, NULL) == NULL);
        CHECK(result.kind == WASM_I32 && result.of.i32 == 42);
        CHECK(c_test_invocations == 1);
        CHECK(wasm_memory_size(c_test_memory) == 2);
        wasm_func_delete(host);
        wasm_functype_delete(type);
        c_test_world_delete(&world, 0);
    }
    CHECK(ran >= 2);
}

ISOLINE_TEST_CASE(deleteInsideCallbackIsDeferred)
{
    static int info = 9;
    struct c_test_world world;
    wasm_functype_t* const type = c_test_i32_type(0, 0);
    wasm_func_t* host = NULL;
    wasm_extern_t const* imports[1];
    wasm_val_vec_t none = WASM_EMPTY_VEC;
    wasm_trap_t* trap = NULL;
    wasm_limits_t const limits = { 1, wasm_limits_max_default };
    wasm_memorytype_t* const memoryType = wasm_memorytype_new(&limits);
    REQUIRE(c_test_world_new(&world, NULL, c_test_calls, sizeof c_test_calls));
    c_test_store = world.store;
    c_test_memory = wasm_memory_new(world.store, memoryType);
    host = wasm_func_new(world.store, type, c_test_delete_store);
    imports[0] = wasm_func_as_extern_const(host);
    REQUIRE(c_test_instantiate(&world, imports, 1));
    c_test_finalized = 0;
    wasm_func_set_host_info_with_finalizer(host, &info, c_test_finalize);
    c_test_invocations = 0;
    /* The callback deletes its own store: the call returns as it would, and the store ends with it. */
    CHECK(wasm_func_call(c_test_export(&world, 0), &none, &none) == NULL);
    CHECK(c_test_invocations == 1);
    CHECK(c_test_finalized == 1);
    /* Every later call is refused. */
    trap = wasm_func_call(c_test_export(&world, 0), &none, &none);
    REQUIRE(trap != NULL);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_ARGUMENT_MISMATCH);
    wasm_trap_delete(trap);
    CHECK(c_test_code_of(isoline_func_call(host, NULL, 0, NULL, 0, NULL)) == ISOLINE_ERROR_STORE_DELETED);
    CHECK(c_test_finalized == 1);
    wasm_memory_delete(c_test_memory);
    wasm_memorytype_delete(memoryType);
    wasm_func_delete(host);
    wasm_functype_delete(type);
    c_test_world_delete(&world, 1);
}

ISOLINE_TEST_CASE(nullArgumentsRefused)
{
    wasm_func_t* func = NULL;
    wasm_trap_t* trap = wasm_func_call(NULL, NULL, NULL);
    CHECK(trap != NULL && isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_ARGUMENT_MISMATCH);
    wasm_trap_delete(trap);
    CHECK(c_test_code_of(isoline_func_call(NULL, NULL, 0, NULL, 0, NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_func_new(NULL, NULL, NULL, NULL, NULL, &func))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_caller_invoke(NULL, NULL, NULL, 0, NULL, 0, NULL))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_caller_memory(NULL, 0, NULL, NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(wasm_func_new(NULL, NULL, NULL) == NULL
          && wasm_func_new_with_env(NULL, NULL, NULL, NULL, NULL) == NULL);
    CHECK(isoline_trap_failure(NULL) == ISOLINE_CALL_FAILURE_INVALID);
    CHECK(isoline_trap_new_host_trap(NULL, 1) == NULL);
    CHECK(!isoline_trap_code(NULL, NULL, NULL) && !isoline_trap_refused_growth(NULL, NULL, NULL));
    CHECK(!isoline_trap_exception(NULL, NULL, NULL, 0, NULL) && !isoline_error_trap(NULL, NULL));
    wasm_trap_delete(NULL);
    wasm_frame_delete(NULL);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
