/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Isoline's own example of a WASI command (plan P17b Tasks 11 and 13): runs command-hello.wasm, a
 * wasi:cli/command that writes "hello\n" to its standard output, on a WASI host whose standard output is a
 * callback of the embedder's, and reports how the command ended. Nothing beyond spec §13's defaults is
 * granted but an argument. Run in the directory that holds command-hello.wasm.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <isoline/c/isoline.h>

/* What the guest wrote to its standard output. */
typedef struct captured_t
{
    char bytes[256];
    size_t length;
} captured_t;

/* The standard output callback: on the thread that runs the command, inside isoline_wasi_run_command(). */
static void ISOLINE_CALL write_output(void* context,
                                      isoline_stdio_stream_t stream,
                                      uint8_t const* bytes,
                                      size_t length)
{
    captured_t* const captured = (captured_t*) context;
    if (stream != ISOLINE_STDIO_OUTPUT || captured->length + length > sizeof captured->bytes)
        return;
    memcpy(captured->bytes + captured->length, bytes, length);
    captured->length += length;
}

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

/* The bytes of the file @p name in @p out; 0 when it cannot be read. */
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

/* The name of how a command ended. */
static char const* end_name(isoline_command_end_t end)
{
    switch (end)
    {
        case ISOLINE_COMMAND_RETURNED: return "returned";
        case ISOLINE_COMMAND_EXIT_REQUESTED: return "exit requested";
        case ISOLINE_COMMAND_TRAPPED: return "trapped";
        case ISOLINE_COMMAND_TIMED_OUT: return "timed out";
        default: return "other";
    }
}

int main(void)
{
    /* The component model features a wasi:cli/command of WASI 0.3 uses. */
    static isoline_component_feature_t const features[] = {
        ISOLINE_COMPONENT_FEATURE_ASYNC,          ISOLINE_COMPONENT_FEATURE_MAP,
        ISOLINE_COMPONENT_FEATURE_IMPLEMENTS,     ISOLINE_COMPONENT_FEATURE_MORE_ASYNC_BUILTINS,
        ISOLINE_COMPONENT_FEATURE_STACKFUL_ASYNC, ISOLINE_COMPONENT_FEATURE_ERROR_CONTEXT,
    };
    captured_t captured = { { 0 }, 0 };
    wasm_engine_t* engine = NULL;
    wasm_byte_vec_t binary;
    isoline_component_options_t* component_options = NULL;
    isoline_component_t* component = NULL;
    isoline_wasi_options_t* wasi_options = NULL;
    isoline_wasi_grants_t* grants = NULL;
    isoline_wasi_host_t* host = NULL;
    isoline_component_linker_t* linker = NULL;
    isoline_component_store_t* store = NULL;
    isoline_component_instance_t* instance = NULL;
    isoline_command_outcome_t outcome;
    wasm_trap_t* trap = NULL;
    size_t index = 0;
    int status = 1;

    printf("Initializing...\n");
    engine = wasm_engine_new();

    printf("Loading component...\n");
    if (!read_file("command-hello.wasm", &binary))
    {
        printf("> Error reading command-hello.wasm!\n");
        wasm_engine_delete(engine);
        return 1;
    }
    if (failed(isoline_component_options_new(&component_options), "making the component's options"))
        goto end;
    for (index = 0; index < sizeof features / sizeof features[0]; ++index)
        if (failed(isoline_component_options_set_feature(
                       component_options, features[index], ISOLINE_FEATURE_ENABLED),
                   "enabling a feature"))
            goto end;
    if (failed(isoline_component_new(
                   engine, component_options, (uint8_t const*) binary.data, binary.size, &component),
               "loading the component"))
        goto end;

    printf("Making the WASI host...\n");
    if (failed(isoline_wasi_options_new(&wasi_options), "making the WASI options")
        || failed(
            isoline_wasi_options_set_stdio_mode(wasi_options, ISOLINE_STDIO_OUTPUT, ISOLINE_STDIO_CALLBACK),
            "choosing standard output")
        || failed(isoline_wasi_options_set_stdio_callbacks(wasi_options, NULL, write_output, &captured, NULL),
                  "setting the standard stream callbacks")
        || failed(isoline_wasi_host_new(wasi_options, &host), "making the host"))
        goto end;

    printf("Granting an argument...\n");
    if (failed(isoline_wasi_grants_new(&grants), "making the grants")
        || failed(isoline_wasi_grants_add_argument(grants, "command-hello", 13), "adding the argument"))
        goto end;

    printf("Instantiating component...\n");
    if (failed(isoline_component_linker_new(component_options, &linker), "making the linker")
        || failed(isoline_wasi_host_define(host, linker), "defining WASI")
        || failed(isoline_component_store_new_wasi(engine, NULL, host, grants, &store), "making the store")
        || failed(isoline_component_instantiate(store, component, linker, &instance), "instantiating"))
        goto end;

    printf("Running the command...\n");
    memset(&outcome, 0, sizeof outcome);
    outcome.struct_size = sizeof outcome;
    if (failed(isoline_wasi_run_command(host, store, instance, 10000000000ULL, &outcome, &trap), "running"))
        goto end;
    printf("The command %s, exit code %u.\n", end_name(outcome.end), (unsigned) outcome.exit_code);
    printf("It wrote: \"%.*s\"\n", (int) (captured.length > 0 ? captured.length - 1 : 0), captured.bytes);
    status = outcome.end == ISOLINE_COMMAND_RETURNED && outcome.exit_code == 0 ? 0 : 1;

end:
    printf("Shutting down...\n");
    wasm_trap_delete(trap);
    isoline_component_instance_delete(instance);
    isoline_component_store_delete(store);
    isoline_component_linker_delete(linker);
    isoline_wasi_host_delete(host);
    isoline_wasi_grants_delete(grants);
    isoline_wasi_options_delete(wasi_options);
    isoline_component_delete(component);
    isoline_component_options_delete(component_options);
    wasm_byte_vec_delete(&binary);
    wasm_engine_delete(engine);

    printf("Done.\n");
    return status;
}
