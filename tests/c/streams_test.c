/* SPDX-License-Identifier: Apache-2.0 */
/* Byte streams between a C host and a component, as a C program sees them through the shared library (the
 * P17b amendment's Task 9): a producer serving a guest's reads (1 MiB, checksummed), a consumer serving its
 * writes, a stream the guest drops unread, and NULL arguments refused. The waking from other threads and the
 * bounds are src/isoline/c/Streams_test.cpp's.
 *
 * The component is tests/c/data/components/streams.wat, compiled at build time into ISOLINE_C_COMPONENT_DIR.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <isoline/c/isoline.h>

#define C_TEST_SUITE "streams"
#define C_TEST_CASES(X)        \
    X(hostProducesGuestReads)  \
    X(hostConsumesGuestWrites) \
    X(guestDropEnds)           \
    X(futureRoundTrips)        \
    X(nullArgumentsRefused)
#include "IsolineCTest.h"

#if !defined(ISOLINE_C_COMPONENT_DIR)
    #error "ISOLINE_C_COMPONENT_DIR names the directory of the compiled test components"
#endif

#define C_TEST_MIB 1048576U

static char const c_test_host_wit[] = "package local:host;\n"
                                      "interface bytes {\n"
                                      "  give: func() -> stream<u8>;\n"
                                      "  take: func(s: stream<u8>);\n"
                                      "  give-future: func() -> future<list<u8>>;\n"
                                      "  take-future: func(f: future<list<u8>>);\n"
                                      "}\n";

/* The code of @p error, which it deletes; 0 for none. */
static isoline_error_code_t c_test_code_of(isoline_error_t* error)
{
    isoline_error_code_t const code = error == NULL ? 0 : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/* The compiled component @p name loaded with @p engine; NULL when it does not load. */
static isoline_component_t* c_test_component(wasm_engine_t* engine, char const* name)
{
    char path[1024];
    FILE* file = NULL;
    long size = 0;
    uint8_t* bytes = NULL;
    isoline_component_t* component = NULL;
    snprintf(path, sizeof path, "%s/%s.wasm", ISOLINE_C_COMPONENT_DIR, name);
    file = c_test_open_read(path);
    if (file == NULL)
        return NULL;
    if (fseek(file, 0, SEEK_END) == 0 && (size = ftell(file)) > 0 && fseek(file, 0, SEEK_SET) == 0)
    {
        bytes = (uint8_t*) malloc((size_t) size);
        if (bytes != NULL && fread(bytes, 1, (size_t) size, file) == (size_t) size)
            isoline_error_delete(isoline_component_new(engine, NULL, bytes, (size_t) size, &component));
    }
    free(bytes);
    fclose(file);
    return component;
}

/* The u32 sum of the first @p count bytes of the stream byte i of which is i mod 256. */
static uint32_t c_test_sum_of(uint32_t count)
{
    uint32_t sum = 0;
    uint32_t index = 0;
    for (index = 0; index < count; ++index)
        sum += index & 0xFFU;
    return sum;
}

/* What the producer and the consumer did. */
typedef struct c_test_host_t
{
    uint32_t written; /* bytes the producer wrote */
    int produceAsks;  /* how often the producer was asked */
    int producerEnds; /* how often its finalizer ran */
    uint32_t read;    /* bytes the consumer read */
    uint32_t readSum; /* their sum */
    int consumerEnds; /* how often its finalizer ran */
    uint8_t chunk[65536];
} c_test_host_t;

static isoline_error_t* ISOLINE_CALL c_test_produce(void* context,
                                                    isoline_stream_destination_t* destination,
                                                    isoline_stream_finish_t finish,
                                                    isoline_stream_waker_t const* waker,
                                                    isoline_stream_progress_t* outProgress)
{
    c_test_host_t* const host = (c_test_host_t*) context;
    uint32_t remaining = isoline_stream_destination_remaining(destination);
    uint32_t index = 0;
    uint32_t taken = 0;
    isoline_error_t* error = NULL;
    (void) waker;
    ++host->produceAsks;
    if (finish == ISOLINE_STREAM_FINISH)
    {
        *outProgress = ISOLINE_STREAM_CANCELLED;
        return NULL;
    }
    if (remaining > sizeof host->chunk)
        remaining = sizeof host->chunk;
    if (remaining > C_TEST_MIB - host->written)
        remaining = C_TEST_MIB - host->written;
    for (index = 0; index < remaining; ++index)
        host->chunk[index] = (uint8_t) ((host->written + index) & 0xFFU);
    error = isoline_stream_destination_write(destination, host->chunk, remaining, &taken);
    if (error != NULL)
        return error;
    host->written += taken;
    *outProgress = (isoline_stream_progress_t) (host->written == C_TEST_MIB ? ISOLINE_STREAM_DROPPED
                                                                            : ISOLINE_STREAM_COMPLETED);
    return NULL;
}

static void ISOLINE_CALL c_test_producer_end(void* context)
{
    ++((c_test_host_t*) context)->producerEnds;
}

static isoline_error_t* ISOLINE_CALL c_test_consume(void* context,
                                                    isoline_stream_source_t* source,
                                                    isoline_stream_finish_t finish,
                                                    isoline_stream_waker_t const* waker,
                                                    isoline_stream_progress_t* outProgress)
{
    c_test_host_t* const host = (c_test_host_t*) context;
    uint32_t read = 0;
    uint32_t index = 0;
    isoline_error_t* error = NULL;
    (void) waker;
    if (finish == ISOLINE_STREAM_FINISH)
    {
        *outProgress = ISOLINE_STREAM_CANCELLED;
        return NULL;
    }
    error = isoline_stream_source_read(source, host->chunk, sizeof host->chunk, &read);
    if (error != NULL)
        return error;
    for (index = 0; index < read; ++index)
        host->readSum += host->chunk[index];
    host->read += read;
    *outProgress = ISOLINE_STREAM_COMPLETED;
    return NULL;
}

static void ISOLINE_CALL c_test_consumer_end(void* context)
{
    ++((c_test_host_t*) context)->consumerEnds;
}

static isoline_error_t* ISOLINE_CALL c_test_give(void* context,
                                                 isoline_component_caller_t* caller,
                                                 isoline_component_values_t const* arguments,
                                                 isoline_component_value_builder_t* results)
{
    (void) caller;
    (void) arguments;
    return isoline_component_value_builder_stream(results, c_test_produce, context, c_test_producer_end);
}

static isoline_error_t* ISOLINE_CALL c_test_take(void* context,
                                                 isoline_component_caller_t* caller,
                                                 isoline_component_values_t const* arguments,
                                                 isoline_component_value_builder_t* results)
{
    isoline_component_value_t stream = { 0, 0 };
    isoline_error_t* error = isoline_component_values_root(arguments, 0, &stream);
    (void) caller;
    (void) results;
    if (error != NULL)
        return error;
    return isoline_component_value_stream_consume(
        arguments, stream, c_test_consume, context, c_test_consumer_end);
}

static uint8_t const c_test_future_value[] = { 7, 8, 9 };

static isoline_error_t* ISOLINE_CALL c_test_produce_future(void* context,
                                                           isoline_stream_finish_t finish,
                                                           isoline_stream_waker_t const* waker,
                                                           uint8_t const** outBytes,
                                                           size_t* outLength,
                                                           isoline_stream_progress_t* outProgress)
{
    (void) context;
    (void) waker;
    *outBytes = c_test_future_value;
    *outLength = sizeof c_test_future_value;
    *outProgress = (isoline_stream_progress_t) (finish == ISOLINE_STREAM_FINISH ? ISOLINE_STREAM_CANCELLED
                                                                                : ISOLINE_STREAM_COMPLETED);
    return NULL;
}

static isoline_error_t* ISOLINE_CALL c_test_consume_future(void* context, uint8_t const* bytes, size_t length)
{
    c_test_host_t* const host = (c_test_host_t*) context;
    size_t index = 0;
    for (index = 0; index < length; ++index)
        host->readSum += bytes[index];
    host->read += (uint32_t) length;
    return NULL;
}

static isoline_error_t* ISOLINE_CALL c_test_give_future(void* context,
                                                        isoline_component_caller_t* caller,
                                                        isoline_component_values_t const* arguments,
                                                        isoline_component_value_builder_t* results)
{
    (void) caller;
    (void) arguments;
    return isoline_component_value_builder_future(
        results, c_test_produce_future, context, c_test_producer_end);
}

static isoline_error_t* ISOLINE_CALL c_test_take_future(void* context,
                                                        isoline_component_caller_t* caller,
                                                        isoline_component_values_t const* arguments,
                                                        isoline_component_value_builder_t* results)
{
    isoline_component_value_t future = { 0, 0 };
    isoline_error_t* error = isoline_component_values_root(arguments, 0, &future);
    (void) caller;
    (void) results;
    if (error != NULL)
        return error;
    return isoline_component_value_future_consume(
        arguments, future, c_test_consume_future, context, c_test_consumer_end);
}

/* streams.wat in a store, its host functions the test's. */
typedef struct c_test_rig_t
{
    wasm_engine_t* engine;
    isoline_component_t* component;
    isoline_component_interface_t* host;
    isoline_component_linker_t* linker;
    isoline_component_store_t* store;
    isoline_component_instance_t* instance;
} c_test_rig_t;

static c_test_rig_t c_test_rig(c_test_host_t* host)
{
    c_test_rig_t rig = { NULL, NULL, NULL, NULL, NULL, NULL };
    rig.engine = wasm_engine_new();
    rig.component = c_test_component(rig.engine, "streams");
    isoline_error_delete(isoline_component_interface_new(
        c_test_host_wit, sizeof c_test_host_wit - 1, "local:host/bytes", 16, &rig.host));
    isoline_error_delete(isoline_component_interface_bind_func(rig.host, "give", 4, c_test_give, host, NULL));
    isoline_error_delete(isoline_component_interface_bind_func(rig.host, "take", 4, c_test_take, host, NULL));
    isoline_error_delete(
        isoline_component_interface_bind_func(rig.host, "give-future", 11, c_test_give_future, host, NULL));
    isoline_error_delete(
        isoline_component_interface_bind_func(rig.host, "take-future", 11, c_test_take_future, host, NULL));
    isoline_error_delete(isoline_component_linker_new(NULL, &rig.linker));
    isoline_error_delete(isoline_component_linker_define_interface(rig.linker, rig.host));
    isoline_error_delete(isoline_component_store_new(rig.engine, NULL, &rig.store));
    if (rig.component != NULL)
        isoline_error_delete(
            isoline_component_instantiate(rig.store, rig.component, rig.linker, &rig.instance));
    return rig;
}

static void c_test_rig_delete(c_test_rig_t* rig)
{
    isoline_component_instance_delete(rig->instance);
    isoline_component_store_delete(rig->store);
    isoline_component_linker_delete(rig->linker);
    isoline_component_interface_delete(rig->host);
    isoline_component_delete(rig->component);
    wasm_engine_delete(rig->engine);
}

/* Calls the export @p name with @p argument when @p hasArgument: its u32 result, or 0 for none; @p ok is 0
 * when the call failed. */
static uint32_t c_test_call(
    c_test_rig_t const* rig, char const* name, int hasArgument, uint32_t argument, int* ok)
{
    isoline_component_func_t* func = NULL;
    isoline_component_value_builder_t* builder = NULL;
    isoline_component_values_t* arguments = NULL;
    isoline_component_values_t* results = NULL;
    isoline_component_value_t root = { 0, 0 };
    wasm_trap_t* trap = NULL;
    uint32_t result = 0;
    *ok = 0;
    if (rig->instance == NULL
        || isoline_component_instance_func(rig->instance, name, strlen(name), &func) != NULL)
        return 0;
    isoline_error_delete(isoline_component_func_arguments(func, &builder));
    if (hasArgument)
        isoline_error_delete(isoline_component_value_builder_scalar(builder, argument));
    isoline_error_delete(isoline_component_value_builder_finish(builder, &arguments));
    if (isoline_component_func_call(func, arguments, &results, &trap) == NULL && trap == NULL)
    {
        *ok = 1;
        if (isoline_component_values_count(results) > 0
            && isoline_component_values_root(results, 0, &root) == NULL)
            result = (uint32_t) isoline_component_value_scalar_bits(results, root);
    }
    wasm_trap_delete(trap);
    isoline_component_values_delete(results);
    isoline_component_values_delete(arguments);
    isoline_component_value_builder_delete(builder);
    isoline_component_func_delete(func);
    return result;
}

static c_test_host_t c_test_host;

ISOLINE_TEST_CASE(hostProducesGuestReads)
{
    c_test_rig_t rig;
    int ok = 0;
    memset(&c_test_host, 0, sizeof c_test_host);
    rig = c_test_rig(&c_test_host);
    CHECK(c_test_call(&rig, "sum", 1, 0xFFFFFFFFU, &ok) == c_test_sum_of(C_TEST_MIB));
    CHECK(ok);
    CHECK(c_test_host.written == C_TEST_MIB);
    CHECK(c_test_host.produceAsks >= 16);
    c_test_rig_delete(&rig);
    CHECK(c_test_host.producerEnds == 1);
}

ISOLINE_TEST_CASE(hostConsumesGuestWrites)
{
    c_test_rig_t rig;
    int ok = 0;
    memset(&c_test_host, 0, sizeof c_test_host);
    rig = c_test_rig(&c_test_host);
    c_test_call(&rig, "send", 1, C_TEST_MIB, &ok);
    CHECK(ok);
    CHECK(c_test_host.read == C_TEST_MIB);
    CHECK(c_test_host.readSum == c_test_sum_of(C_TEST_MIB));
    c_test_rig_delete(&rig);
    CHECK(c_test_host.consumerEnds == 1);
}

ISOLINE_TEST_CASE(guestDropEnds)
{
    c_test_rig_t rig;
    int ok = 0;
    memset(&c_test_host, 0, sizeof c_test_host);
    rig = c_test_rig(&c_test_host);
    c_test_call(&rig, "drop-given", 0, 0, &ok);
    CHECK(ok);
    CHECK(c_test_host.produceAsks == 0);
    CHECK(c_test_host.producerEnds == 1);
    c_test_rig_delete(&rig);
}

ISOLINE_TEST_CASE(futureRoundTrips)
{
    c_test_rig_t rig;
    int ok = 0;
    memset(&c_test_host, 0, sizeof c_test_host);
    rig = c_test_rig(&c_test_host);
    CHECK(c_test_call(&rig, "fsum", 0, 0, &ok) == 7 + 8 + 9);
    CHECK(ok);
    c_test_call(&rig, "fsend", 1, 300, &ok);
    CHECK(ok);
    CHECK(c_test_host.read == 300);
    CHECK(c_test_host.readSum == c_test_sum_of(300));
    c_test_rig_delete(&rig);
    CHECK(c_test_host.producerEnds == 1);
    CHECK(c_test_host.consumerEnds == 1);
}

ISOLINE_TEST_CASE(nullArgumentsRefused)
{
    uint32_t count = 0;
    isoline_component_value_t const none = { 0, 0 };
    memset(&c_test_host, 0, sizeof c_test_host);
    CHECK(isoline_stream_destination_remaining(NULL) == 0);
    CHECK(isoline_stream_source_remaining(NULL) == 0);
    CHECK(c_test_code_of(isoline_stream_destination_write(NULL, NULL, 0, &count))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_stream_source_read(NULL, NULL, 0, &count))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(isoline_stream_waker_copy(NULL) == NULL);
    isoline_stream_waker_wake(NULL);
    isoline_stream_waker_delete(NULL);
    CHECK(c_test_code_of(
              isoline_component_value_builder_stream(NULL, c_test_produce, &c_test_host, c_test_producer_end))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_host.producerEnds == 1);
    CHECK(c_test_code_of(isoline_component_value_stream_consume(
              NULL, none, c_test_consume, &c_test_host, c_test_consumer_end))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_host.consumerEnds == 1);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
