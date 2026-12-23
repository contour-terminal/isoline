/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Isoline's own example of components (plan P17b Task 13): loads hello.wasm, a component exporting
 * `hello: func() -> string`, instantiates it in a component store and calls it synchronously, then reads the
 * string it returned. Run in the directory that holds hello.wasm.
 */
#include <stdio.h>
#include <stdlib.h>

#include <isoline/c/isoline.h>

/* Prints @p error's message under @p what, deletes it, and says whether there was one. */
static int failed(isoline_error_t* error, char const* what)
{
    if (error == NULL)
        return 0;
    fprintf(stderr,
            "> Error %s: %.*s\n",
            what,
            (int) isoline_error_message_length(error),
            isoline_error_message(error));
    isoline_error_delete(error);
    return 1;
}

/* The bytes of the file @p name in @p out (malloc'ed); 0 when it cannot be read. */
static int read_file(char const* name, wasm_byte_vec_t* out)
{
    FILE* file = NULL;
#ifdef _MSC_VER
    /* MSVC's C runtime deprecates fopen() for fopen_s(), which C11 does not require (Annex K). */
    if (fopen_s(&file, name, "rb") != 0)
        file = NULL;
#else
    file = fopen(name, "rb");
#endif
    long size = 0;
    if (file == NULL)
        return 0;
    if (fseek(file, 0, SEEK_END) != 0 || (size = ftell(file)) <= 0 || fseek(file, 0, SEEK_SET) != 0)
    {
        fclose(file);
        return 0;
    }
    wasm_byte_vec_new_uninitialized(out, (size_t) size);
    if (fread(out->data, 1, (size_t) size, file) != (size_t) size)
    {
        wasm_byte_vec_delete(out);
        fclose(file);
        return 0;
    }
    fclose(file);
    return 1;
}

int main(void)
{
    wasm_engine_t* engine = NULL;
    wasm_byte_vec_t binary;
    isoline_component_t* component = NULL;
    isoline_component_linker_t* linker = NULL;
    isoline_component_store_t* store = NULL;
    isoline_component_instance_t* instance = NULL;
    isoline_component_func_t* hello = NULL;
    isoline_component_value_builder_t* builder = NULL;
    isoline_component_values_t* arguments = NULL;
    isoline_component_values_t* results = NULL;
    isoline_component_value_t root = { 0, 0 };
    wasm_byte_vec_t text;
    wasm_trap_t* trap = NULL;
    int status = 1;

    printf("Initializing...\n");
    engine = wasm_engine_new();

    printf("Loading component...\n");
    if (!read_file("hello.wasm", &binary))
    {
        printf("> Error reading hello.wasm!\n");
        wasm_engine_delete(engine);
        return 1;
    }
    if (failed(isoline_component_new(engine, NULL, (uint8_t const*) binary.data, binary.size, &component),
               "loading the component"))
        goto end;

    printf("Instantiating component...\n");
    if (failed(isoline_component_linker_new(NULL, &linker), "making the linker")
        || failed(isoline_component_store_new(engine, NULL, &store), "making the store")
        || failed(isoline_component_instantiate(store, component, linker, &instance), "instantiating"))
        goto end;

    printf("Extracting export...\n");
    if (failed(isoline_component_instance_func(instance, "hello", 5, &hello), "finding hello"))
        goto end;

    printf("Calling export...\n");
    if (failed(isoline_component_func_arguments(hello, &builder), "making its arguments")
        || failed(isoline_component_value_builder_finish(builder, &arguments), "finishing its arguments")
        || failed(isoline_component_func_call(hello, arguments, &results, &trap), "calling hello"))
        goto end;
    if (trap != NULL)
    {
        printf("> Trapped!\n");
        goto end;
    }

    printf("Reading result...\n");
    if (failed(isoline_component_values_root(results, 0, &root), "reading the result")
        || failed(isoline_component_value_string_utf8(results, root, &text), "reading the string"))
        goto end;
    printf("hello() = \"%.*s\"\n", (int) text.size, text.data);
    wasm_byte_vec_delete(&text);
    status = 0;

end:
    printf("Shutting down...\n");
    wasm_trap_delete(trap);
    isoline_component_values_delete(results);
    isoline_component_values_delete(arguments);
    isoline_component_value_builder_delete(builder);
    isoline_component_func_delete(hello);
    isoline_component_instance_delete(instance);
    isoline_component_store_delete(store);
    isoline_component_linker_delete(linker);
    isoline_component_delete(component);
    wasm_byte_vec_delete(&binary);
    wasm_engine_delete(engine);

    printf("Done.\n");
    return status;
}
