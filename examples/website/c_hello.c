/* SPDX-License-Identifier: Apache-2.0
 *
 * Embedding from C with the standard wasm.h alone (website/embedding-c.md): a host function the guest
 * imports, a call of the guest's export with wasm_func_call(), and the trap of a guest that fails. Nothing
 * here is Isoline's own but the header it includes. The page shows the regions between the --8<-- markers.
 */

/* --8<-- [start:guest] */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include <isoline/c/isoline.h>

/*
 * (module
 *   (import "host" "print" (func $print (param i32)))
 *   (func (export "add") (param i32 i32) (result i32)
 *     (call $print (i32.add (local.get 0) (local.get 1)))
 *     (i32.add (local.get 0) (local.get 1)))
 *   (func (export "fail") unreachable))
 */
static uint8_t const Guest[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,       /* magic and version */
    0x01, 0x0e, 0x03, 0x60, 0x01, 0x7f, 0x00,             /* type 0: (i32) -> () */
    0x60, 0x02, 0x7f, 0x7f, 0x01, 0x7f,                   /* type 1: (i32 i32) -> i32 */
    0x60, 0x00, 0x00,                                     /* type 2: () -> () */
    0x02, 0x0e, 0x01, 0x04, 'h',  'o',  's',  't',        /* import "host" */
    0x05, 'p',  'r',  'i',  'n',  't',  0x00, 0x00,       /*   "print", a function of type 0 */
    0x03, 0x03, 0x02, 0x01, 0x02,                         /* functions 1 and 2, of types 1 and 2 */
    0x07, 0x0e, 0x02, 0x03, 'a',  'd',  'd',  0x00, 0x01, /* export "add": function 1 */
    0x04, 'f',  'a',  'i',  'l',  0x00, 0x02,             /* export "fail": function 2 */
    0x0a, 0x14, 0x02,                                     /* the code of two functions */
    0x0e, 0x00, 0x20, 0x00, 0x20, 0x01, 0x6a, 0x10, 0x00, /*   add */
    0x20, 0x00, 0x20, 0x01, 0x6a, 0x0b,                   /*   ... */
    0x03, 0x00, 0x00, 0x0b,                               /*   fail: unreachable */
};
/* --8<-- [end:guest] */

/* --8<-- [start:host-function] */
/* The host function the guest imports as host.print: it reads its one argument and returns no trap. */
static wasm_trap_t* print(wasm_val_vec_t const* arguments, wasm_val_vec_t* results)
{
    (void) results;
    printf("the guest printed %" PRId32 "\n", arguments->data[0].of.i32);
    return NULL;
}
/* --8<-- [end:host-function] */

/* --8<-- [start:trap] */
/* Prints what ended a call: wasm.h's trap message, a byte vector that holds its terminating NUL. */
static void printTrap(char const* call, wasm_trap_t* trap)
{
    wasm_message_t message;
    wasm_trap_message(trap, &message);
    printf("%s trapped: %.*s\n", call, (int) message.size, message.data);
    wasm_byte_vec_delete(&message);
    wasm_trap_delete(trap);
}
/* --8<-- [end:trap] */

int main(void)
{
    /* --8<-- [start:load] */
    wasm_engine_t* engine = wasm_engine_new();
    wasm_store_t* store = wasm_store_new(engine);
    wasm_byte_vec_t binary;
    wasm_byte_vec_new(&binary, sizeof Guest, (char const*) Guest);
    wasm_module_t* module = wasm_module_new(store, &binary);
    wasm_byte_vec_delete(&binary);
    if (module == NULL)
    {
        fprintf(stderr, "the guest is no valid module\n");
        wasm_store_delete(store);
        wasm_engine_delete(engine);
        return EXIT_FAILURE;
    }
    /* --8<-- [end:load] */

    /* --8<-- [start:instantiate] */
    /* The imports, by position: the module's first import is host.print. */
    wasm_functype_t* printType = wasm_functype_new_1_0(wasm_valtype_new_i32());
    wasm_func_t* printFunction = wasm_func_new(store, printType, print);
    wasm_functype_delete(printType);
    wasm_extern_t* imports[] = { wasm_func_as_extern(printFunction) };
    wasm_extern_vec_t importVector = WASM_ARRAY_VEC(imports);
    wasm_trap_t* trap = NULL;
    wasm_instance_t* instance = wasm_instance_new(store, module, &importVector, &trap);
    if (instance == NULL)
    {
        if (trap != NULL)
            printTrap("instantiation", trap);
        wasm_func_delete(printFunction);
        wasm_module_delete(module);
        wasm_store_delete(store);
        wasm_engine_delete(engine);
        return EXIT_FAILURE;
    }
    /* --8<-- [end:instantiate] */

    /* --8<-- [start:call] */
    /* The exports, in the module's order: add, then fail. */
    wasm_extern_vec_t exports;
    wasm_instance_exports(instance, &exports);
    wasm_func_t const* add = wasm_extern_as_func_const(exports.data[0]);
    wasm_func_t const* fail = wasm_extern_as_func_const(exports.data[1]);

    wasm_val_t arguments[2] = { WASM_I32_VAL(6), WASM_I32_VAL(7) };
    wasm_val_t results[1] = { WASM_INIT_VAL };
    wasm_val_vec_t argumentVector = WASM_ARRAY_VEC(arguments);
    wasm_val_vec_t resultVector = WASM_ARRAY_VEC(results);
    trap = wasm_func_call(add, &argumentVector, &resultVector);
    int status = EXIT_SUCCESS;
    if (trap == NULL)
        printf("add(6, 7) = %" PRId32 "\n", results[0].of.i32);
    else
    {
        printTrap("add", trap);
        status = EXIT_FAILURE;
    }
    /* --8<-- [end:call] */

    /* --8<-- [start:fail] */
    wasm_val_vec_t none = WASM_EMPTY_VEC;
    trap = wasm_func_call(fail, &none, &none);
    if (trap != NULL)
        printTrap("fail()", trap);
    else
        status = EXIT_FAILURE;
    /* --8<-- [end:fail] */

    /* --8<-- [start:teardown] */
    wasm_extern_vec_delete(&exports);
    wasm_instance_delete(instance);
    wasm_func_delete(printFunction);
    wasm_module_delete(module);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
    return status;
    /* --8<-- [end:teardown] */
}
