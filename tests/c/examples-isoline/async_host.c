/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Isoline's own example of an asynchronous host function driven from an event loop (plan P17b Task 13, the
 * amendment's Tasks 5+6 and 7). slow.wasm imports the host's `local:host/api#slow: async func(x: u32) -> u32`
 * and re-exports it. The host's start callback keeps the call's completion and hands it to a worker thread,
 * which settles it later; the store's wake callback writes a byte to a pipe (an event on Windows) that the
 * main loop waits on, as an epoll or kqueue loop would, and the loop runs the store when it wakes. Run in the
 * directory that holds slow.wasm.
 */
#if !defined(_WIN32)
    /* nanosleep, pipe and poll are POSIX; strict ISO C hides nanosleep otherwise (glibc). */
    #define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>

#include <isoline/c/isoline.h>

#if defined(_WIN32)
    #define WIN32_LEAN_AND_MEAN
    #include <windows.h>
#else
    #include <fcntl.h>
    #include <poll.h>
    #include <pthread.h>
    #include <time.h>
    #include <unistd.h>
#endif

static char const host_wit[] = "package local:host;\n"
                               "interface api {\n"
                               "  slow: async func(x: u32) -> u32;\n"
                               "}\n";

/* The loop's wake-up: a pipe's read end it polls (an event on Windows), written by the wake callback. */
typedef struct waker_t
{
#if defined(_WIN32)
    HANDLE event;
#else
    int pipe[2];
#endif
} waker_t;

/* The call the host keeps: its completion, and the argument it was called with. */
typedef struct pending_t
{
    isoline_host_completion_t* completion;
    uint32_t argument;
} pending_t;

/* The store's wake callback: any thread, a hint. It only signals the loop; it never calls into Isoline. */
static void ISOLINE_CALL wake(void* context)
{
    waker_t* const waker = (waker_t*) context;
#if defined(_WIN32)
    SetEvent(waker->event);
#else
    char const byte = 1;
    ssize_t const written = write(waker->pipe[1], &byte, 1); /* a full pipe is already a wake-up */
    (void) written;
#endif
}

/* Waits until the wake callback signalled, for at most ten seconds; drains the signal. 0 on a timeout. */
static int wait_for_wake(waker_t* waker)
{
#if defined(_WIN32)
    return WaitForSingleObject(waker->event, 10000) == WAIT_OBJECT_0;
#else
    struct pollfd readable = { waker->pipe[0], POLLIN, 0 };
    char drained[64];
    if (poll(&readable, 1, 10000) != 1)
        return 0;
    while (read(waker->pipe[0], drained, sizeof drained) > 0)
        ;
    return 1;
#endif
}

/* The result producer: runs on the store's thread, once, and builds slow's result. */
static isoline_error_t* ISOLINE_CALL produce(void* context, isoline_component_value_builder_t* results)
{
    pending_t const* const pending = (pending_t const*) context;
    return isoline_component_value_builder_scalar(results, (uint64_t) pending->argument + 1);
}

/* The host's start of slow: it keeps the completion for the worker, and returns at once. */
static void ISOLINE_CALL start_slow(void* context,
                                    isoline_component_caller_t* caller,
                                    isoline_component_values_t const* arguments,
                                    isoline_host_completion_t* completion)
{
    pending_t* const pending = (pending_t*) context;
    isoline_component_value_t root = { 0, 0 };
    (void) caller;
    isoline_error_delete(isoline_component_values_root(arguments, 0, &root));
    pending->argument = (uint32_t) isoline_component_value_scalar_bits(arguments, root);
    pending->completion = completion;
    printf("Host: slow(%u) started.\n", (unsigned) pending->argument);
}

/* The worker: some time later, it settles the call from its own thread. */
#if defined(_WIN32)
static DWORD WINAPI settle_later(LPVOID context)
#else
static void* settle_later(void* context)
#endif
{
    pending_t* const pending = (pending_t*) context;
#if defined(_WIN32)
    Sleep(50);
#else
    struct timespec const pause = { 0, 50000000 };
    nanosleep(&pause, NULL);
#endif
    isoline_error_delete(isoline_host_completion_resolve(pending->completion, produce, pending, NULL));
    isoline_host_completion_release(pending->completion);
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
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

int main(void)
{
    waker_t waker;
    pending_t pending = { NULL, 0 };
    wasm_engine_t* engine = NULL;
    wasm_byte_vec_t binary;
    isoline_component_t* component = NULL;
    isoline_component_interface_t* api = NULL;
    isoline_component_linker_t* linker = NULL;
    isoline_component_store_options_t* options = NULL;
    isoline_component_store_t* store = NULL;
    isoline_component_instance_t* instance = NULL;
    isoline_component_func_t* slow = NULL;
    isoline_component_value_builder_t* builder = NULL;
    isoline_component_values_t* arguments = NULL;
    isoline_component_values_t* results = NULL;
    isoline_component_value_t root = { 0, 0 };
    isoline_call_t* call = NULL;
    isoline_tick_result_t tick = ISOLINE_TICK_IDLE;
    isoline_run_outcome_t outcome = ISOLINE_RUN_IDLE;
    wasm_trap_t* trap = NULL;
    int worker_started = 0;
    int status = 1;
#if defined(_WIN32)
    HANDLE worker = NULL;
    waker.event = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (waker.event == NULL)
        return 1;
#else
    pthread_t worker;
    /* Both ends never block: a wake callback must not, and the loop drains what is there. */
    if (pipe(waker.pipe) != 0 || fcntl(waker.pipe[0], F_SETFL, O_NONBLOCK) != 0
        || fcntl(waker.pipe[1], F_SETFL, O_NONBLOCK) != 0)
        return 1;
#endif

    printf("Initializing...\n");
    engine = wasm_engine_new();

    printf("Loading component...\n");
    if (!read_file("slow.wasm", &binary))
    {
        printf("> Error reading slow.wasm!\n");
        wasm_engine_delete(engine);
        return 1;
    }
    if (failed(isoline_component_new(engine, NULL, (uint8_t const*) binary.data, binary.size, &component),
               "loading the component"))
        goto end;

    printf("Defining the host's interface...\n");
    if (failed(isoline_component_interface_new(host_wit, sizeof host_wit - 1, "local:host/api", 14, &api),
               "reading the WIT")
        || failed(isoline_component_interface_bind_async_func(api, "slow", 4, start_slow, &pending, NULL),
                  "binding slow")
        || failed(isoline_component_linker_new(NULL, &linker), "making the linker")
        || failed(isoline_component_linker_define_interface(linker, api), "defining the interface"))
        goto end;

    printf("Instantiating component...\n");
    if (failed(isoline_component_store_options_new(&options), "making the store's options")
        || failed(isoline_component_store_options_set_wake_callback(options, wake, &waker, NULL),
                  "setting the wake callback")
        || failed(isoline_component_store_new(engine, options, &store), "making the store")
        || failed(isoline_component_instantiate(store, component, linker, &instance), "instantiating")
        || failed(isoline_component_instance_func(instance, "slow", 4, &slow), "finding slow"))
        goto end;

    printf("Calling slow(41) without waiting...\n");
    if (failed(isoline_component_func_arguments(slow, &builder), "making its arguments")
        || failed(isoline_component_value_builder_scalar(builder, 41), "building its argument")
        || failed(isoline_component_value_builder_finish(builder, &arguments), "finishing its arguments")
        || failed(isoline_component_func_call_async(slow, arguments, &call, &trap), "starting slow"))
        goto end;
    if (failed(isoline_component_store_tick(store, &tick), "running a turn"))
        goto end;
    printf("Store: %s.\n",
           tick == ISOLINE_TICK_AWAITING_HOST ? "awaiting the host" : "not awaiting the host");

    printf("Settling it from a worker thread...\n");
#if defined(_WIN32)
    worker = CreateThread(NULL, 0, settle_later, &pending, 0, NULL);
    worker_started = worker != NULL;
#else
    worker_started = pthread_create(&worker, NULL, settle_later, &pending) == 0;
#endif
    if (!worker_started)
        goto end;

    printf("Waiting for the wake callback...\n");
    while (isoline_call_state(call) == ISOLINE_CALL_RUNNING)
    {
        if (!wait_for_wake(&waker))
        {
            printf("> No wake-up within ten seconds!\n");
            goto end;
        }
        /* A wake-up is a hint: run what is ready, never wait inside the store. */
        if (failed(isoline_component_store_run_until(store, call, 0, &outcome), "running the store"))
            goto end;
    }
    printf("Woken: the call %s.\n",
           isoline_call_state(call) == ISOLINE_CALL_RETURNED ? "returned" : "failed");

    printf("Reading result...\n");
    if (failed(isoline_call_take_results(call, &results, &trap), "taking the results") || trap != NULL
        || failed(isoline_component_values_root(results, 0, &root), "reading the result"))
        goto end;
    printf("slow(41) = %u\n", (unsigned) isoline_component_value_scalar_bits(results, root));
    status = 0;

end:
    printf("Shutting down...\n");
    if (worker_started)
    {
#if defined(_WIN32)
        WaitForSingleObject(worker, INFINITE);
        CloseHandle(worker);
#else
        pthread_join(worker, NULL);
#endif
    }
    else
        isoline_host_completion_release(pending.completion); /* abandons a call no worker settles */
    wasm_trap_delete(trap);
    isoline_call_delete(call);
    isoline_component_values_delete(results);
    isoline_component_values_delete(arguments);
    isoline_component_value_builder_delete(builder);
    isoline_component_func_delete(slow);
    isoline_component_instance_delete(instance);
    isoline_component_store_delete(store);
    isoline_component_store_options_delete(options);
    isoline_component_linker_delete(linker);
    isoline_component_interface_delete(api);
    isoline_component_delete(component);
    wasm_byte_vec_delete(&binary);
    wasm_engine_delete(engine);
#if defined(_WIN32)
    CloseHandle(waker.event);
#else
    close(waker.pipe[0]);
    close(waker.pipe[1]);
#endif

    printf("Done.\n");
    return status;
}
