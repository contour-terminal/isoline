/* SPDX-License-Identifier: Apache-2.0 */
/* The C API's threading rules (plan P17a, D6), held by test: an engine and a shared module are used from any
 * thread; a store and everything in it is used by one thread at a time and may move between threads;
 * isoline_interrupt_handle_interrupt() ends a call from another thread, and its handle outlives its store;
 * errors are values any thread may read; a thread's preparation is passed through, and explicit bounds need
 * none. Every wait has a 10 s watchdog (ThreadShim.h). Label threading. */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ThreadShim.h"
#include <isoline/c/isoline.h>

#define C_TEST_SUITE              "threads"
#define C_TEST_SHARE_CASES(X)     X(sharedModuleEightStores) X(storeMovesBetweenThreads)
#define C_TEST_INTERRUPT_CASES(X) X(interruptFromOtherThread) X(handleOutlivesStore)
#define C_TEST_OTHER_CASES(X)     X(errorsCrossThreads) X(preparationPassedThrough) X(storeOnASmallStack)
#define C_TEST_CASES(X)           C_TEST_SHARE_CASES(X) C_TEST_INTERRUPT_CASES(X) C_TEST_OTHER_CASES(X)
#include "IsolineCTest.h"

/* (module (func (export "loop") (loop (br 0))) (func (export "add") (param i32 i32) (result i32)
 *         local.get 0 local.get 1 i32.add)) */
static uint8_t const c_test_module[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x0a, 0x02, 0x60, 0x00, 0x00, 0x60,
    0x02, 0x7f, 0x7f, 0x01, 0x7f, 0x03, 0x03, 0x02, 0x00, 0x01, 0x07, 0x0e, 0x02, 0x04, 0x6c,
    0x6f, 0x6f, 0x70, 0x00, 0x00, 0x03, 0x61, 0x64, 0x64, 0x00, 0x01, 0x0a, 0x11, 0x02, 0x07,
    0x00, 0x03, 0x40, 0x0c, 0x00, 0x0b, 0x0b, 0x07, 0x00, 0x20, 0x00, 0x20, 0x01, 0x6a, 0x0b,
};

/* How many threads share the module, and how many calls each makes. */
#define C_TEST_THREADS 8
#define C_TEST_CALLS   1000

/* A store and the module's two exports in it. */
typedef struct c_test_world_t
{
    wasm_store_t* store;
    wasm_instance_t* instance;
    wasm_extern_vec_t exports;
} c_test_world_t;

static int c_test_world_new(c_test_world_t* world, wasm_engine_t* engine, wasm_module_t const* module)
{
    memset(world, 0, sizeof *world);
    world->store = wasm_store_new(engine);
    if (world->store == NULL)
        return 0;
    world->instance = wasm_instance_new(world->store, module, NULL, NULL);
    if (world->instance == NULL)
        return 0;
    wasm_instance_exports(world->instance, &world->exports);
    return world->exports.size == 2;
}

static void c_test_world_delete(c_test_world_t* world)
{
    wasm_extern_vec_delete(&world->exports);
    wasm_instance_delete(world->instance);
    wasm_store_delete(world->store);
}

static wasm_module_t* c_test_module_new(wasm_engine_t* engine)
{
    wasm_module_t* module = NULL;
    isoline_error_t* const error = isoline_module_new(engine, c_test_module, sizeof c_test_module, &module);
    isoline_error_delete(error);
    return module;
}

/* Calls add(i, 1) @p count times; returns how many gave i + 1. */
static int c_test_add_calls(c_test_world_t const* world, int count)
{
    wasm_func_t const* const add = wasm_extern_as_func_const(world->exports.data[1]);
    int good = 0;
    int index = 0;
    for (index = 0; index < count; ++index)
    {
        wasm_val_t arguments[2];
        wasm_val_t result;
        wasm_val_vec_t argumentVector = { 2, arguments };
        wasm_val_vec_t resultVector = { 1, &result };
        wasm_trap_t* trap = NULL;
        arguments[0].kind = WASM_I32;
        arguments[0].of.i32 = index;
        arguments[1].kind = WASM_I32;
        arguments[1].of.i32 = 1;
        result.kind = WASM_I32;
        result.of.i32 = 0;
        trap = wasm_func_call(add, &argumentVector, &resultVector);
        if (trap == NULL && result.kind == WASM_I32 && result.of.i32 == index + 1)
            ++good;
        wasm_trap_delete(trap);
    }
    return good;
}

typedef struct c_test_sharer_t
{
    wasm_engine_t* engine;
    wasm_shared_module_t const* shared;
    int good;
} c_test_sharer_t;

static void c_test_sharer(void* context)
{
    c_test_sharer_t* const sharer = context;
    c_test_world_t world = { NULL, NULL, { 0, NULL } };
    wasm_store_t* const store = wasm_store_new(sharer->engine);
    wasm_module_t* const module = wasm_module_obtain(store, sharer->shared);
    if (module != NULL && c_test_world_new(&world, sharer->engine, module))
        sharer->good = c_test_add_calls(&world, C_TEST_CALLS);
    if (module != NULL)
        c_test_world_delete(&world);
    wasm_module_delete(module);
    wasm_store_delete(store);
}

ISOLINE_TEST_CASE(sharedModuleEightStores)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_module_t* const module = c_test_module_new(engine);
    wasm_shared_module_t* shared = NULL;
    c_test_sharer_t sharers[C_TEST_THREADS];
    c_test_thread_t threads[C_TEST_THREADS];
    int index = 0;
    REQUIRE(module != NULL);
    shared = wasm_module_share(module);
    REQUIRE(shared != NULL);
    c_test_watchdog_start(10, "sharedModuleEightStores");
    for (index = 0; index < C_TEST_THREADS; ++index)
    {
        sharers[index].engine = engine;
        sharers[index].shared = shared;
        sharers[index].good = 0;
        REQUIRE(c_test_thread_start(&threads[index], &c_test_sharer, &sharers[index]) == 0);
    }
    for (index = 0; index < C_TEST_THREADS; ++index)
        c_test_thread_join(&threads[index]);
    c_test_watchdog_stop();
    for (index = 0; index < C_TEST_THREADS; ++index)
        CHECK(sharers[index].good == C_TEST_CALLS);
    wasm_shared_module_delete(shared);
    wasm_module_delete(module);
    wasm_engine_delete(engine);
}

typedef struct c_test_mover_t
{
    c_test_world_t* world;
    int good;
} c_test_mover_t;

static void c_test_mover(void* context)
{
    c_test_mover_t* const mover = context;
    mover->good = c_test_add_calls(mover->world, 100);
}

ISOLINE_TEST_CASE(storeMovesBetweenThreads)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_module_t* const module = c_test_module_new(engine);
    c_test_world_t world = { NULL, NULL, { 0, NULL } };
    c_test_mover_t first = { &world, 0 };
    c_test_mover_t second = { &world, 0 };
    c_test_thread_t thread;
    REQUIRE(module != NULL && c_test_world_new(&world, engine, module));
    c_test_watchdog_start(10, "storeMovesBetweenThreads");
    /* One thread at a time: the store moves to the first thread, then to the second, then back. */
    REQUIRE(c_test_thread_start(&thread, &c_test_mover, &first) == 0);
    c_test_thread_join(&thread);
    REQUIRE(c_test_thread_start(&thread, &c_test_mover, &second) == 0);
    c_test_thread_join(&thread);
    c_test_watchdog_stop();
    CHECK(first.good == 100);
    CHECK(second.good == 100);
    CHECK(c_test_add_calls(&world, 10) == 10);
    c_test_world_delete(&world);
    wasm_module_delete(module);
    wasm_engine_delete(engine);
}

static void c_test_interrupter(void* context)
{
    c_test_sleep_ms(50);
    isoline_interrupt_handle_interrupt((isoline_interrupt_handle_t const*) context);
}

ISOLINE_TEST_CASE(interruptFromOtherThread)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_module_t* const module = c_test_module_new(engine);
    c_test_world_t world = { NULL, NULL, { 0, NULL } };
    isoline_interrupt_handle_t* handle = NULL;
    wasm_val_vec_t none = { 0, NULL };
    wasm_val_vec_t results = { 0, NULL };
    wasm_trap_t* trap = NULL;
    c_test_thread_t thread;
    REQUIRE(module != NULL && c_test_world_new(&world, engine, module));
    handle = isoline_store_interrupt_handle(world.store);
    REQUIRE(handle != NULL);
    c_test_watchdog_start(10, "interruptFromOtherThread: loop (br 0)");
    REQUIRE(c_test_thread_start(&thread, &c_test_interrupter, handle) == 0);
    trap = wasm_func_call(wasm_extern_as_func_const(world.exports.data[0]), &none, &results);
    c_test_thread_join(&thread);
    c_test_watchdog_stop();
    REQUIRE(trap != NULL);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_INTERRUPTED);
    CHECK(isoline_interrupt_handle_is_interrupted(handle));
    wasm_trap_delete(trap);
    isoline_interrupt_handle_delete(handle);
    c_test_world_delete(&world);
    wasm_module_delete(module);
    wasm_engine_delete(engine);
}

typedef struct c_test_late_t
{
    isoline_interrupt_handle_t* handle;
    int interrupted;
} c_test_late_t;

static void c_test_late_interrupter(void* context)
{
    c_test_late_t* const late = context;
    isoline_interrupt_handle_interrupt(late->handle);
    late->interrupted = isoline_interrupt_handle_is_interrupted(late->handle);
    isoline_interrupt_handle_delete(late->handle);
}

ISOLINE_TEST_CASE(handleOutlivesStore)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    c_test_late_t late = { NULL, 0 };
    c_test_thread_t thread;
    REQUIRE(store != NULL);
    late.handle = isoline_store_interrupt_handle(store);
    REQUIRE(late.handle != NULL);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
    /* The store and its engine are gone; the handle, used and deleted on another thread, is not. */
    c_test_watchdog_start(10, "handleOutlivesStore");
    REQUIRE(c_test_thread_start(&thread, &c_test_late_interrupter, &late) == 0);
    c_test_thread_join(&thread);
    c_test_watchdog_stop();
    CHECK(late.interrupted);
}

typedef struct c_test_errors_t
{
    wasm_engine_t* engine;
    isoline_error_t* error;
} c_test_errors_t;

static void c_test_error_maker(void* context)
{
    c_test_errors_t* const errors = context;
    static uint8_t const garbage[] = { 0x00, 0x61, 0x73, 0x6d, 0x02 };
    wasm_module_t* module = NULL;
    errors->error = isoline_module_new(errors->engine, garbage, sizeof garbage, &module);
}

static void c_test_error_deleter(void* context)
{
    c_test_errors_t* const errors = context;
    isoline_error_delete(errors->error);
    errors->error = NULL;
}

ISOLINE_TEST_CASE(errorsCrossThreads)
{
    c_test_errors_t errors = { wasm_engine_new(), NULL };
    c_test_thread_t thread;
    c_test_watchdog_start(10, "errorsCrossThreads");
    /* Made on one thread, read on another, deleted on a third. */
    REQUIRE(c_test_thread_start(&thread, &c_test_error_maker, &errors) == 0);
    c_test_thread_join(&thread);
    REQUIRE(errors.error != NULL);
    CHECK(isoline_error_code(errors.error) == ISOLINE_ERROR_DECODE);
    CHECK(isoline_error_message_length(errors.error) > 0);
    CHECK(strlen(isoline_error_message(errors.error)) == isoline_error_message_length(errors.error));
    REQUIRE(c_test_thread_start(&thread, &c_test_error_deleter, &errors) == 0);
    c_test_thread_join(&thread);
    c_test_watchdog_stop();
    CHECK(errors.error == NULL);
    wasm_engine_delete(errors.engine);
}

typedef struct c_test_preparer_t
{
    wasm_engine_t const* engine;
    isoline_thread_preparation_t* preparation;
    isoline_error_code_t code;
} c_test_preparer_t;

static void c_test_preparer(void* context)
{
    c_test_preparer_t* const preparer = context;
    isoline_error_t* const error = isoline_engine_prepare_thread(preparer->engine, &preparer->preparation);
    preparer->code = isoline_error_code(error);
    isoline_error_delete(error);
}

ISOLINE_TEST_CASE(preparationPassedThrough)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_module_t* const module = c_test_module_new(engine);
    c_test_world_t world = { NULL, NULL, { 0, NULL } };
    c_test_preparer_t preparer = { NULL, NULL, 0 };
    c_test_mover_t mover;
    c_test_thread_t thread;
    REQUIRE(module != NULL && c_test_world_new(&world, engine, module));
    preparer.engine = engine;
    mover.world = &world;
    mover.good = 0;
    c_test_watchdog_start(10, "preparationPassedThrough");
    /* A token another thread's preparation made is accepted here, where it is deleted. */
    REQUIRE(c_test_thread_start(&thread, &c_test_preparer, &preparer) == 0);
    c_test_thread_join(&thread);
    CHECK(preparer.code == 0);
    CHECK(c_test_add_calls(&world, 10) == 10);
    isoline_thread_preparation_delete(preparer.preparation);
    /* Explicit bounds need none: a thread that never prepared calls all the same. */
    REQUIRE(c_test_thread_start(&thread, &c_test_mover, &mover) == 0);
    c_test_thread_join(&thread);
    c_test_watchdog_stop();
    CHECK(mover.good == 100);
    c_test_world_delete(&world);
    wasm_module_delete(module);
    wasm_engine_delete(engine);
}

/* The stack macOS gives a thread that pthread_create() makes with default attributes. */
#define C_TEST_SMALL_STACK ((size_t) 512 * 1024)

/* What a thread of the small stack made, and how its store fitted. */
typedef struct c_test_small_stack_t
{
    wasm_engine_t* engine;
    wasm_module_t const* module;
    int made;
    int good;
    uint64_t nestings;
    isoline_error_code_t asGiven;
} c_test_small_stack_t;

static void c_test_small_stack(void* context)
{
    c_test_small_stack_t* const small = context;
    c_test_world_t world = { NULL, NULL, { 0, NULL } };
    small->made = c_test_world_new(&world, small->engine, small->module);
    if (small->made)
    {
        small->good = c_test_add_calls(&world, 10);
        isoline_error_delete(
            isoline_store_limit(world.store, ISOLINE_LIMIT_NESTED_INVOCATIONS, &small->nestings));
    }
    if (world.store != NULL)
        c_test_world_delete(&world);
    /* The engine's limits as given: refused where the thread's stack holds fewer nestings. */
    {
        isoline_store_options_t* options = NULL;
        wasm_store_t* store = NULL;
        isoline_error_t* error = isoline_store_options_new(&options);
        if (error == NULL)
            error = isoline_store_options_set_stack_fit(options, ISOLINE_STACK_FIT_AS_GIVEN);
        if (error == NULL)
            error = isoline_store_new(small->engine, options, &store);
        small->asGiven = isoline_error_code(error);
        isoline_error_delete(error);
        wasm_store_delete(store);
        isoline_store_options_delete(options);
    }
}

ISOLINE_TEST_CASE(storeOnASmallStack)
{
    static isoline_execution_engine_t const engines[] = { ISOLINE_EXECUTION_ENGINE_REFERENCE,
                                                          ISOLINE_EXECUTION_ENGINE_INTERPRETER,
                                                          ISOLINE_EXECUTION_ENGINE_COMPILED };
    size_t index = 0;
    c_test_watchdog_start(30, "storeOnASmallStack");
    for (index = 0; index < sizeof engines / sizeof engines[0]; ++index)
    {
        isoline_error_t* const availability = isoline_engine_availability(engines[index]);
        isoline_engine_options_t* options = NULL;
        wasm_engine_t* engine = NULL;
        wasm_module_t* module = NULL;
        c_test_small_stack_t small = { NULL, NULL, 0, 0, 0, 0 };
        c_test_thread_t thread;
        uint64_t engineNestings = 0;
        if (availability != NULL)
        {
            isoline_error_delete(availability);
            continue;
        }
        REQUIRE(isoline_engine_options_new(&options) == NULL);
        REQUIRE(isoline_engine_options_set_engine(options, engines[index]) == NULL);
        REQUIRE(isoline_engine_new(options, &engine) == NULL);
        isoline_engine_options_delete(options);
        module = c_test_module_new(engine);
        REQUIRE(module != NULL);
        small.engine = engine;
        small.module = module;
        /* wasm_store_new() of the engine's limits fits the thread it is made on: fewer nestings where its
         * stack holds fewer, never NULL. */
        REQUIRE(c_test_thread_start_with_stack(&thread, &c_test_small_stack, &small, C_TEST_SMALL_STACK)
                == 0);
        c_test_thread_join(&thread);
        CHECK(small.made);
        CHECK(small.good == 10);
        REQUIRE(isoline_engine_limit(engine, ISOLINE_LIMIT_NESTED_INVOCATIONS, &engineNestings) == NULL);
        CHECK(small.nestings > 0);
        CHECK(small.nestings <= engineNestings);
        /* ISOLINE_STACK_FIT_AS_GIVEN keeps the engine's nestings, refused only where the fit lowered them.
         * The fit sets the store options' reserved stack aside and as given does not, so the fit may lower a
         * limit that as given accepts: the interpreter of a -O2 build on this stack, 92 of 100 nestings. */
        CHECK((small.asGiven == 0 || small.asGiven == (isoline_error_code_t) ISOLINE_ERROR_INVALID_ARGUMENT));
        CHECK((small.asGiven == 0 || small.nestings < engineNestings));
        wasm_module_delete(module);
        wasm_engine_delete(engine);
    }
    c_test_watchdog_stop();
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
