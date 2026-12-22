/* SPDX-License-Identifier: Apache-2.0
 *
 * The C API's quick start (docs/c-api.md): an engine of chosen options, a store, a module, an instance and a
 * call, with every refusal an error value. The page shows the regions between the --8<-- markers.
 */

/* --8<-- [start:program] */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include <isoline/c/isoline.h>

/* (module (func (export "add") (param i32 i32) (result i32) (i32.add (local.get 0) (local.get 1)))) */
static uint8_t const Guest[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,                   /* magic and version */
    0x01, 0x07, 0x01, 0x60, 0x02, 0x7f, 0x7f, 0x01, 0x7f,             /* type: (i32 i32) -> i32 */
    0x03, 0x02, 0x01, 0x00,                                           /* function 0 of type 0 */
    0x07, 0x07, 0x01, 0x03, 'a',  'd',  'd',  0x00, 0x00,             /* export "add" */
    0x0a, 0x09, 0x01, 0x07, 0x00, 0x20, 0x00, 0x20, 0x01, 0x6a, 0x0b, /* its code */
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

int main(void)
{
    /* The engine: options set key by key, then made into an engine. */
    isoline_engine_options_t* options = NULL;
    if (failed("options", isoline_engine_options_new(&options)))
        return EXIT_FAILURE;
    isoline_error_t* error = isoline_engine_options_set_limit(options, ISOLINE_LIMIT_MEMORY_BYTES, 1u << 20);
    wasm_engine_t* engine = NULL;
    if (error == NULL)
        error = isoline_engine_new(options, &engine);
    isoline_engine_options_delete(options);
    if (failed("engine", error))
        return EXIT_FAILURE;

    wasm_store_t* store = wasm_store_new(engine);
    wasm_module_t* module = NULL;
    wasm_instance_t* instance = NULL;
    if (failed("module", isoline_module_new(engine, Guest, sizeof Guest, &module))
        || failed("instance", isoline_instance_new(store, module, NULL, 0, &instance, NULL)))
    {
        wasm_module_delete(module);
        wasm_store_delete(store);
        wasm_engine_delete(engine);
        return EXIT_FAILURE;
    }

    /* The call, through wasm.h: the export is the instance's first. */
    wasm_extern_vec_t exports;
    wasm_instance_exports(instance, &exports);
    wasm_func_t const* add = wasm_extern_as_func_const(exports.data[0]);
    wasm_val_t arguments[2] = { WASM_I32_VAL(6), WASM_I32_VAL(7) };
    wasm_val_t results[1] = { WASM_INIT_VAL };
    wasm_val_vec_t argumentVector = WASM_ARRAY_VEC(arguments);
    wasm_val_vec_t resultVector = WASM_ARRAY_VEC(results);
    wasm_trap_t* trap = wasm_func_call(add, &argumentVector, &resultVector);
    int const status = trap == NULL ? EXIT_SUCCESS : EXIT_FAILURE;
    if (trap == NULL)
        printf("add(6, 7) = %" PRId32 "\n", results[0].of.i32);
    wasm_trap_delete(trap);

    /* A module that is not WebAssembly is an error value, never an abort. */
    wasm_module_t* broken = NULL;
    error = isoline_module_new(engine, Guest, 4, &broken);
    printf("a truncated module: %s\n", isoline_error_code_name(isoline_error_code(error)));
    isoline_error_delete(error);

    wasm_extern_vec_delete(&exports);
    wasm_instance_delete(instance);
    wasm_module_delete(module);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
    return status;
}
/* --8<-- [end:program] */
