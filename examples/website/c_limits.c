/* SPDX-License-Identifier: Apache-2.0
 *
 * Limits from C, through isoline.h (website/embedding-c.md): an engine's limits set key by key, a store that
 * overrides one of them, a memory growth the store refuses, and a guest that never ends stopped by the step
 * budget, its trap saying why. Every fallible isoline_ call is checked. The page shows the regions between
 * the
 * --8<-- markers.
 */

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <isoline/c/isoline.h>

/*
 * (module
 *   (memory 1)
 *   (func (export "grow") (param i32) (result i32) (memory.grow (local.get 0)))
 *   (func (export "spin") (loop $forever (br $forever))))
 */
static uint8_t const Guest[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,                   /* magic and version */
    0x01, 0x09, 0x02, 0x60, 0x01, 0x7f, 0x01, 0x7f, 0x60, 0x00, 0x00, /* types: i32 -> i32, () -> () */
    0x03, 0x03, 0x02, 0x00, 0x01,                                     /* functions of types 0 and 1 */
    0x05, 0x03, 0x01, 0x00, 0x01,                                     /* a memory of one page */
    0x07, 0x0f, 0x02, 0x04, 'g',  'r',  'o',  'w',  0x00, 0x00,       /* export "grow": function 0 */
    0x04, 's',  'p',  'i',  'n',  0x00, 0x01,                         /* export "spin": function 1 */
    0x0a, 0x10, 0x02, 0x06, 0x00, 0x20, 0x00, 0x40, 0x00, 0x0b,       /* grow's code */
    0x07, 0x00, 0x03, 0x40, 0x0c, 0x00, 0x0b, 0x0b,                   /* spin's code */
};

/* Prints an error and deletes it; a fallible isoline_ function returns NULL on success. */
static int failed(char const* what, isoline_error_t* error)
{
    if (error == NULL)
        return 0;
    fprintf(stderr,
            "%s: %s (%s)\n",
            what,
            isoline_error_message(error),
            isoline_error_code_name(isoline_error_code(error)));
    isoline_error_delete(error);
    return 1;
}

/* Makes the engine of the example: limits for every store of it. */
static wasm_engine_t* makeEngine(void)
{
    /* --8<-- [start:engine] */
    isoline_engine_options_t* options = NULL;
    if (failed("options", isoline_engine_options_new(&options)))
        return NULL;
    /* Every store of the engine: 16 pages of memory in all, a call depth of 1000. */
    isoline_error_t* error =
        isoline_engine_options_set_limit(options, ISOLINE_LIMIT_MEMORY_BYTES, 16u * 65536u);
    if (error == NULL)
        error = isoline_engine_options_set_limit(options, ISOLINE_LIMIT_CALL_DEPTH, 1000);
    wasm_engine_t* engine = NULL;
    if (error == NULL)
        error = isoline_engine_new(options, &engine);
    isoline_engine_options_delete(options);
    if (failed("engine", error))
        return NULL;
    /* --8<-- [end:engine] */
    return engine;
}

/* Shows that a value past a limit's width is an error value, not an abort. */
static void refuseAWideLimit(void)
{
    /* --8<-- [start:refused] */
    isoline_engine_options_t* options = NULL;
    if (failed("options", isoline_engine_options_new(&options)))
        return;
    /* The call depth is a count of 32 bits: a larger value is refused, and the options are unchanged. */
    isoline_error_t* error = isoline_engine_options_set_limit(options, ISOLINE_LIMIT_CALL_DEPTH, UINT64_MAX);
    printf("%s = UINT64_MAX: %s\n",
           isoline_limit_name(ISOLINE_LIMIT_CALL_DEPTH),
           isoline_error_code_name(isoline_error_code(error)));
    isoline_error_delete(error);
    isoline_engine_options_delete(options);
    /* --8<-- [end:refused] */
}

/* Makes a store of @p engine whose step budget is its own. */
static wasm_store_t* makeStore(wasm_engine_t* engine)
{
    /* --8<-- [start:store] */
    /* This store alone: a million steps (calls and loop rounds) per outermost call, then a trap. */
    isoline_store_options_t* options = NULL;
    if (failed("store options", isoline_store_options_new(&options)))
        return NULL;
    isoline_error_t* error = isoline_store_options_set_limit(options, ISOLINE_LIMIT_STEPS, 1000000);
    wasm_store_t* store = NULL;
    if (error == NULL)
        error = isoline_store_new(engine, options, &store);
    isoline_store_options_delete(options);
    if (failed("store", error))
        return NULL;
    /* --8<-- [end:store] */
    return store;
}

/* Prints the limit @p limit of @p store, and how much of it the store holds. */
static int printLimit(wasm_store_t const* store, isoline_limit_t limit)
{
    /* --8<-- [start:read] */
    uint64_t value = 0;
    uint64_t used = 0;
    if (failed("limit", isoline_store_limit(store, limit, &value))
        || failed("used", isoline_store_used(store, limit, &used)))
        return 1;
    printf("%s: %" PRIu64 " used of %" PRIu64 "\n", isoline_limit_name(limit), used, value);
    /* --8<-- [end:read] */
    return 0;
}

/* Calls the guest's two exports: a growth the store refuses, and a loop the step budget ends. */
static int run(wasm_store_t* store, wasm_instance_t const* instance)
{
    wasm_extern_vec_t exports;
    wasm_instance_exports(instance, &exports);
    wasm_func_t const* grow = wasm_extern_as_func_const(exports.data[0]);
    wasm_func_t const* spin = wasm_extern_as_func_const(exports.data[1]);
    int status = EXIT_SUCCESS;

    /* --8<-- [start:grow] */
    /* Growing past the store's memory limit is refused: memory.grow gives -1 and the guest runs on. */
    wasm_val_t arguments[1] = { WASM_I32_VAL(100) };
    wasm_val_t results[1] = { WASM_INIT_VAL };
    wasm_val_vec_t argumentVector = WASM_ARRAY_VEC(arguments);
    wasm_val_vec_t resultVector = WASM_ARRAY_VEC(results);
    wasm_trap_t* trap = wasm_func_call(grow, &argumentVector, &resultVector);
    if (trap == NULL)
        printf("grow(100 pages) = %" PRId32 "\n", results[0].of.i32);
    else
        status = EXIT_FAILURE;
    wasm_trap_delete(trap);
    /* --8<-- [end:grow] */
    if (printLimit(store, ISOLINE_LIMIT_MEMORY_BYTES) != 0)
        status = EXIT_FAILURE;

    /* --8<-- [start:spin] */
    /* A loop that never ends: the step budget stops it, and the trap says which limit it was. */
    wasm_val_vec_t none = WASM_EMPTY_VEC;
    trap = wasm_func_call(spin, &none, &none);
    isoline_trap_code_t code = 0;
    if (trap != NULL && isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_TRAP
        && isoline_trap_code(trap, &code, NULL) && code == ISOLINE_TRAP_STEP_LIMIT_EXCEEDED)
    {
        wasm_message_t message;
        wasm_trap_message(trap, &message);
        printf("spin() stopped: %.*s\n", (int) message.size, message.data);
        wasm_byte_vec_delete(&message);
    }
    else
        status = EXIT_FAILURE;
    wasm_trap_delete(trap);
    /* --8<-- [end:spin] */

    wasm_extern_vec_delete(&exports);
    return status;
}

int main(void)
{
    refuseAWideLimit();
    wasm_engine_t* engine = makeEngine();
    if (engine == NULL)
        return EXIT_FAILURE;
    wasm_store_t* store = makeStore(engine);
    wasm_module_t* module = NULL;
    wasm_instance_t* instance = NULL;
    int status = EXIT_FAILURE;
    if (store != NULL && !failed("module", isoline_module_new(engine, Guest, sizeof Guest, &module))
        && !failed("instance", isoline_instance_new(store, module, NULL, 0, &instance, NULL)))
        status = run(store, instance);
    wasm_instance_delete(instance);
    wasm_module_delete(module);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
    return status;
}
