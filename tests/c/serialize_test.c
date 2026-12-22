/* SPDX-License-Identifier: Apache-2.0 */
/* Serialized modules as a C program sees them, through the shared library (plan P17a, D10): a module
 * serialized and loaded again within the process runs; engines of one key and one identity read each
 * other's; and nothing the library did not seal under the engine's key loads: another key's object, one
 * tampered with or truncated, random bytes and a size that lies are refused before any of their code is
 * decoded, and an object of another engine identity is refused by the engine. The interpreter has no
 * compiled code to serialize.
 *
 * The compiled engine's rows skip where it is unavailable. Labelled memory and run under the build's cap
 * (tests/c/CMakeLists.txt): it gives a size past every object limit over a buffer of a few bytes. */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <isoline/c/isoline.h>

#define C_TEST_SUITE               "serialize"
#define C_TEST_ROUND_TRIP_CASES(X) X(roundTripInProcess) X(sameKeyAcrossEngines) X(interpreterEngineEmpty)
#define C_TEST_HOSTILE_CASES(X)                                                              \
    X(foreignKeyRefused)                                                                     \
    X(randomKeysDiffer)                                                                      \
    X(tamperedRefused)                                                                       \
    X(truncatedRefused) X(randomBytesRefused) X(lyingSizeRefused) X(identityMismatchRefused) \
        X(cacheKeyOfWrongSizeRefused)
#define C_TEST_CASES(X) C_TEST_ROUND_TRIP_CASES(X) C_TEST_HOSTILE_CASES(X)
#include "IsolineCTest.h"

/* (module (func (export "f") (result i32) i32.const 42)) */
static uint8_t const c_test_answer[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, /* header */
    0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7f,       /* type (func (result i32)) */
    0x03, 0x02, 0x01, 0x00,                         /* func */
    0x07, 0x05, 0x01, 0x01, 0x66, 0x00, 0x00,       /* export "f" */
    0x0a, 0x06, 0x01, 0x04, 0x00, 0x41, 0x2a, 0x0b, /* code: i32.const 42 */
};

/* A key of 32 bytes, each @p seed plus its index. */
static void c_test_key(uint8_t* key, uint8_t seed)
{
    for (size_t index = 0; index < 32; ++index)
        key[index] = (uint8_t) (seed + index);
}

/* The code of @p error, which it deletes; 0 for none. */
static isoline_error_code_t c_test_code_of(isoline_error_t* error)
{
    isoline_error_code_t const code = error == NULL ? 0 : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/* Whether @p error is of @p code and, unless @p detail is 0, of @p detail; deletes it. */
static int c_test_is(isoline_error_t* error, isoline_error_code_t code, uint32_t detail)
{
    int const matches = error != NULL && isoline_error_code(error) == code
                        && (detail == 0 || isoline_error_detail(error) == detail);
    isoline_error_delete(error);
    return matches;
}

/* An engine of @p engine; with the key @p key (32 bytes) unless it is NULL, and tail calls off when
 * @p withoutTailCalls. NULL when it cannot be made. */
static wasm_engine_t* c_test_engine(isoline_execution_engine_t engine,
                                    uint8_t const* key,
                                    int withoutTailCalls)
{
    isoline_engine_options_t* options = NULL;
    wasm_engine_t* made = NULL;
    isoline_error_t* error = isoline_engine_options_new(&options);
    if (error == NULL)
        error = isoline_engine_options_set_engine(options, engine);
    if (error == NULL && key != NULL)
        error = isoline_engine_options_set_cache_key(options, key, 32);
    if (error == NULL && withoutTailCalls)
        error =
            isoline_engine_options_set_feature(options, ISOLINE_FEATURE_TAIL_CALL, ISOLINE_FEATURE_DISABLED);
    if (error == NULL)
        error = isoline_engine_new(options, &made);
    isoline_error_delete(error);
    isoline_engine_options_delete(options);
    return made;
}

/* Whether the compiled engine runs here; a row that needs it skips otherwise. */
static int c_test_compiled_available(void)
{
    isoline_error_t* const error = isoline_engine_availability(ISOLINE_EXECUTION_ENGINE_COMPILED);
    isoline_error_delete(error);
    return error == NULL;
}

/* The answer module, loaded with @p engine and serialized into @p out; whether it was. */
static int c_test_serialized(wasm_engine_t* engine, wasm_byte_vec_t* out)
{
    wasm_module_t* module = NULL;
    if (isoline_module_new(engine, c_test_answer, sizeof c_test_answer, &module) != NULL)
        return 0;
    isoline_error_t* const error = isoline_module_serialize(module, out);
    wasm_module_delete(module);
    if (error != NULL)
    {
        isoline_error_delete(error);
        return 0;
    }
    return out->size > 0;
}

/* What the export "f" of @p module returns in a store of @p engine; -1 when it cannot be called. */
static int32_t c_test_answer_of(wasm_engine_t* engine, wasm_module_t const* module)
{
    int32_t answer = -1;
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_extern_vec_t imports = WASM_EMPTY_VEC;
    wasm_instance_t* const instance = wasm_instance_new(store, module, &imports, NULL);
    if (instance != NULL)
    {
        wasm_extern_vec_t exports = WASM_EMPTY_VEC;
        wasm_instance_exports(instance, &exports);
        wasm_func_t const* const f = exports.size == 1 ? wasm_extern_as_func(exports.data[0]) : NULL;
        wasm_val_t results[1] = { WASM_INIT_VAL };
        wasm_val_vec_t arguments = WASM_EMPTY_VEC;
        wasm_val_vec_t resultVector = WASM_ARRAY_VEC(results);
        if (f != NULL)
        {
            wasm_trap_t* const trap = wasm_func_call(f, &arguments, &resultVector);
            if (trap == NULL && results[0].kind == WASM_I32)
                answer = results[0].of.i32;
            wasm_trap_delete(trap);
        }
        wasm_extern_vec_delete(&exports);
        wasm_instance_delete(instance);
    }
    wasm_store_delete(store);
    return answer;
}

ISOLINE_TEST_CASE(roundTripInProcess)
{
    if (!c_test_compiled_available())
        return;
    wasm_engine_t* const engine = c_test_engine(ISOLINE_EXECUTION_ENGINE_COMPILED, NULL, 0);
    REQUIRE(engine != NULL);
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_byte_vec_t binary;
    wasm_byte_vec_new(&binary, sizeof c_test_answer, (char const*) c_test_answer);
    wasm_module_t* const module = wasm_module_new(store, &binary);
    REQUIRE(module != NULL);

    /* Through wasm.h, as the upstream serialize example does: with the engine's own random key. */
    wasm_byte_vec_t serialized = WASM_EMPTY_VEC;
    wasm_module_serialize(module, &serialized);
    CHECK(serialized.size > 0);
    wasm_module_t* const loaded = wasm_module_deserialize(store, &serialized);
    REQUIRE(loaded != NULL);
    CHECK(c_test_answer_of(engine, loaded) == 42);

    /* Through isoline.h, which says why where wasm.h gives NULL. */
    wasm_module_t* again = NULL;
    CHECK(isoline_module_deserialize(engine, (uint8_t const*) serialized.data, serialized.size, &again)
          == NULL);
    REQUIRE(again != NULL);
    CHECK(c_test_answer_of(engine, again) == 42);

    /* A deserialized module serializes again. */
    wasm_byte_vec_t twice = WASM_EMPTY_VEC;
    CHECK(isoline_module_serialize(again, &twice) == NULL);
    CHECK(twice.size == serialized.size);

    wasm_byte_vec_delete(&twice);
    wasm_module_delete(again);
    wasm_module_delete(loaded);
    wasm_byte_vec_delete(&serialized);
    wasm_module_delete(module);
    wasm_byte_vec_delete(&binary);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(sameKeyAcrossEngines)
{
    if (!c_test_compiled_available())
        return;
    uint8_t key[32];
    c_test_key(key, 7);
    wasm_engine_t* const first = c_test_engine(ISOLINE_EXECUTION_ENGINE_COMPILED, key, 0);
    wasm_engine_t* const second = c_test_engine(ISOLINE_EXECUTION_ENGINE_COMPILED, key, 0);
    REQUIRE(first != NULL && second != NULL);
    wasm_byte_vec_t serialized = WASM_EMPTY_VEC;
    REQUIRE(c_test_serialized(first, &serialized));
    wasm_module_t* module = NULL;
    CHECK(isoline_module_deserialize(second, (uint8_t const*) serialized.data, serialized.size, &module)
          == NULL);
    REQUIRE(module != NULL);
    CHECK(c_test_answer_of(second, module) == 42);
    wasm_module_delete(module);
    wasm_byte_vec_delete(&serialized);
    wasm_engine_delete(second);
    wasm_engine_delete(first);
}

ISOLINE_TEST_CASE(interpreterEngineEmpty)
{
    wasm_engine_t* const engine = c_test_engine(ISOLINE_EXECUTION_ENGINE_INTERPRETER, NULL, 0);
    REQUIRE(engine != NULL);
    wasm_module_t* module = NULL;
    REQUIRE(isoline_module_new(engine, c_test_answer, sizeof c_test_answer, &module) == NULL);
    /* An out vector is uninitialized: what it held before is overwritten, never freed, so it owns nothing
     * here. */
    wasm_byte_t garbage[3] = { 1, 2, 3 };
    wasm_byte_vec_t serialized = { sizeof garbage, garbage };
    wasm_module_serialize(module, &serialized);
    CHECK(serialized.size == 0);
    CHECK(serialized.data == NULL);
    wasm_byte_vec_t again = WASM_EMPTY_VEC;
    /* Detail 1: PrecompiledRefusal::NotCompiledEngine. */
    CHECK(c_test_is(isoline_module_serialize(module, &again), ISOLINE_ERROR_PRECOMPILED_REFUSED, 1));
    CHECK(again.size == 0);
    /* And nothing it is given loads as precompiled code: the bytes are refused as no object of its key. */
    wasm_module_t* loaded = NULL;
    CHECK(c_test_code_of(isoline_module_deserialize(engine, c_test_answer, sizeof c_test_answer, &loaded))
          == ISOLINE_ERROR_OBJECT_REFUSED);
    CHECK(loaded == NULL);
    wasm_module_delete(module);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(foreignKeyRefused)
{
    if (!c_test_compiled_available())
        return;
    uint8_t firstKey[32];
    uint8_t secondKey[32];
    c_test_key(firstKey, 1);
    c_test_key(secondKey, 2);
    wasm_engine_t* const first = c_test_engine(ISOLINE_EXECUTION_ENGINE_COMPILED, firstKey, 0);
    wasm_engine_t* const second = c_test_engine(ISOLINE_EXECUTION_ENGINE_COMPILED, secondKey, 0);
    REQUIRE(first != NULL && second != NULL);
    wasm_byte_vec_t serialized = WASM_EMPTY_VEC;
    REQUIRE(c_test_serialized(first, &serialized));
    wasm_module_t* module = NULL;
    /* Detail 5: cache::ObjectError::ForeignKey. */
    CHECK(c_test_is(
        isoline_module_deserialize(second, (uint8_t const*) serialized.data, serialized.size, &module),
        ISOLINE_ERROR_OBJECT_REFUSED,
        5));
    CHECK(module == NULL);
    wasm_store_t* const store = wasm_store_new(second);
    CHECK(wasm_module_deserialize(store, &serialized) == NULL);
    wasm_store_delete(store);
    wasm_byte_vec_delete(&serialized);
    wasm_engine_delete(second);
    wasm_engine_delete(first);
}

ISOLINE_TEST_CASE(randomKeysDiffer)
{
    if (!c_test_compiled_available())
        return;
    /* Two engines with no key of the embedder's draw two keys: neither reads the other's modules. */
    wasm_engine_t* const first = c_test_engine(ISOLINE_EXECUTION_ENGINE_COMPILED, NULL, 0);
    wasm_engine_t* const second = c_test_engine(ISOLINE_EXECUTION_ENGINE_COMPILED, NULL, 0);
    REQUIRE(first != NULL && second != NULL);
    wasm_byte_vec_t serialized = WASM_EMPTY_VEC;
    REQUIRE(c_test_serialized(first, &serialized));
    wasm_module_t* module = NULL;
    CHECK(c_test_is(
        isoline_module_deserialize(second, (uint8_t const*) serialized.data, serialized.size, &module),
        ISOLINE_ERROR_OBJECT_REFUSED,
        5));
    CHECK(module == NULL);
    wasm_byte_vec_delete(&serialized);
    wasm_engine_delete(second);
    wasm_engine_delete(first);
}

ISOLINE_TEST_CASE(tamperedRefused)
{
    if (!c_test_compiled_available())
        return;
    wasm_engine_t* const engine = c_test_engine(ISOLINE_EXECUTION_ENGINE_COMPILED, NULL, 0);
    REQUIRE(engine != NULL);
    wasm_byte_vec_t serialized = WASM_EMPTY_VEC;
    REQUIRE(c_test_serialized(engine, &serialized));
    /* Every byte, flipped one at a time: none of the objects loads. Past the fixed header, every flip is a
     * MAC that does not verify; within it, a magic, a version or a key id that is not this engine's. */
    size_t refused = 0;
    for (size_t index = 0; index < serialized.size; ++index)
    {
        serialized.data[index] = (char) (serialized.data[index] ^ 0x01);
        wasm_module_t* module = NULL;
        isoline_error_t* const error =
            isoline_module_deserialize(engine, (uint8_t const*) serialized.data, serialized.size, &module);
        refused += c_test_code_of(error) == ISOLINE_ERROR_OBJECT_REFUSED && module == NULL;
        wasm_module_delete(module);
        serialized.data[index] = (char) (serialized.data[index] ^ 0x01);
    }
    CHECK(refused == serialized.size);
    wasm_byte_vec_delete(&serialized);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(truncatedRefused)
{
    if (!c_test_compiled_available())
        return;
    wasm_engine_t* const engine = c_test_engine(ISOLINE_EXECUTION_ENGINE_COMPILED, NULL, 0);
    REQUIRE(engine != NULL);
    wasm_byte_vec_t serialized = WASM_EMPTY_VEC;
    REQUIRE(c_test_serialized(engine, &serialized));
    size_t refused = 0;
    for (size_t size = 0; size < serialized.size; ++size)
    {
        wasm_module_t* module = NULL;
        isoline_error_t* const error =
            isoline_module_deserialize(engine, (uint8_t const*) serialized.data, size, &module);
        refused += c_test_code_of(error) == ISOLINE_ERROR_OBJECT_REFUSED && module == NULL;
        wasm_module_delete(module);
    }
    CHECK(refused == serialized.size);
    wasm_byte_vec_delete(&serialized);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(randomBytesRefused)
{
    wasm_engine_t* const engine =
        c_test_engine(c_test_compiled_available() ? ISOLINE_EXECUTION_ENGINE_COMPILED
                                                  : ISOLINE_EXECUTION_ENGINE_INTERPRETER,
                      NULL,
                      0);
    REQUIRE(engine != NULL);
    size_t const size = (size_t) 1 << 20;
    uint8_t* const bytes = (uint8_t*) malloc(size);
    REQUIRE(bytes != NULL);
    uint32_t state = 0x2545f491u;
    for (size_t round = 0; round < 8; ++round)
    {
        for (size_t index = 0; index < size; ++index)
        {
            state = state * 1664525u + 1013904223u;
            bytes[index] = (uint8_t) (state >> 24);
        }
        /* Even an object's magic in front does not help them. */
        if (round % 2 == 1)
            memcpy(bytes, "\0ISOLINE", 8);
        wasm_module_t* module = NULL;
        CHECK(c_test_code_of(isoline_module_deserialize(engine, bytes, size >> round, &module))
              == ISOLINE_ERROR_OBJECT_REFUSED);
        CHECK(module == NULL);
    }
    free(bytes);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(lyingSizeRefused)
{
    wasm_engine_t* const engine = c_test_engine(ISOLINE_EXECUTION_ENGINE_INTERPRETER, NULL, 0);
    REQUIRE(engine != NULL);
    uint8_t const bytes[8] = { 0 };
    wasm_module_t* module = NULL;
    /* Detail 1: cache::ObjectError::TooLarge, before a byte past the eighth is read or anything allocated. */
    CHECK(c_test_is(isoline_module_deserialize(engine, bytes, (size_t) 3 << 30, &module),
                    ISOLINE_ERROR_OBJECT_REFUSED,
                    1));
    CHECK(c_test_is(
        isoline_module_deserialize(engine, bytes, SIZE_MAX, &module), ISOLINE_ERROR_OBJECT_REFUSED, 1));
    CHECK(module == NULL);
    CHECK(c_test_code_of(isoline_module_deserialize(engine, NULL, 8, &module))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(identityMismatchRefused)
{
    if (!c_test_compiled_available())
        return;
    uint8_t key[32];
    c_test_key(key, 9);
    wasm_engine_t* const first = c_test_engine(ISOLINE_EXECUTION_ENGINE_COMPILED, key, 0);
    wasm_engine_t* const other = c_test_engine(ISOLINE_EXECUTION_ENGINE_COMPILED, key, 1);
    REQUIRE(first != NULL && other != NULL);
    wasm_byte_vec_t serialized = WASM_EMPTY_VEC;
    REQUIRE(c_test_serialized(first, &serialized));
    wasm_module_t* module = NULL;
    /* Detail 4: PrecompiledRefusal::IdentityMismatch: the key verifies, the engine refuses. */
    CHECK(c_test_is(
        isoline_module_deserialize(other, (uint8_t const*) serialized.data, serialized.size, &module),
        ISOLINE_ERROR_PRECOMPILED_REFUSED,
        4));
    CHECK(module == NULL);
    wasm_byte_vec_delete(&serialized);
    wasm_engine_delete(other);
    wasm_engine_delete(first);
}

ISOLINE_TEST_CASE(cacheKeyOfWrongSizeRefused)
{
    isoline_engine_options_t* options = NULL;
    REQUIRE(isoline_engine_options_new(&options) == NULL);
    uint8_t key[33] = { 0 };
    CHECK(c_test_code_of(isoline_engine_options_set_cache_key(options, key, 31))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_engine_options_set_cache_key(options, key, 33))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_engine_options_set_cache_key(options, NULL, 32))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_engine_options_set_cache_key(NULL, key, 32))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(isoline_engine_options_set_cache_key(options, key, 32) == NULL);
    isoline_engine_options_delete(options);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
