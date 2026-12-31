/* SPDX-License-Identifier: Apache-2.0 */
/* Engines and their keyed options as a C program sees them, through the shared library: every key checked
 * against its row (an unknown one refused, a value past its width refused), every limit row set and read
 * back, an unmet prerequisite and an unavailable engine refused as values, a wasm_config_t consumed once,
 * and thread-preparation tokens that nest. */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <isoline/c/isoline.h>

#define C_TEST_SUITE "engine"
#define C_TEST_OPTION_CASES(X) \
    X(unknownKeyRefused) X(limitOutOfRowRangeRefused) X(everyLimitRowSettable) X(unknownValuesRefused)
#define C_TEST_ENGINE_CASES(X)  \
    X(unmetPrerequisiteRefused) \
    X(unavailableEngineRefused) X(explicitCpuFeaturesMissingRefused) X(defaultEngineIsResolved)
#define C_TEST_OTHER_CASES(X) \
    X(configConsumedOnce) X(prepareThreadTokenNests) X(nullArgumentsRefused) X(engineMayOutliveOptions)
#define C_TEST_CASES(X) C_TEST_OPTION_CASES(X) C_TEST_ENGINE_CASES(X) C_TEST_OTHER_CASES(X)
#include "IsolineCTest.h"

/* The code of @p error, which it deletes. */
static isoline_error_code_t c_test_code_of(isoline_error_t* error)
{
    isoline_error_code_t const code = isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/* Fresh options of the defaults; NULL when they could not be made. */
static isoline_engine_options_t* c_test_options(void)
{
    isoline_engine_options_t* options = NULL;
    isoline_error_t* const error = isoline_engine_options_new(&options);
    if (error != NULL)
    {
        isoline_error_delete(error);
        return NULL;
    }
    return options;
}

/* The highest limit key the library names, found by its names: the keys are dense from 1. */
static isoline_limit_t c_test_last_limit(void)
{
    isoline_limit_t limit = 1;
    while (isoline_limit_name(limit + 1) != NULL)
        ++limit;
    return limit;
}

ISOLINE_TEST_CASE(unknownKeyRefused)
{
    isoline_engine_options_t* const options = c_test_options();
    REQUIRE(options != NULL);
    CHECK(c_test_code_of(isoline_engine_options_set_limit(options, 9999, 1)) == ISOLINE_ERROR_UNKNOWN_OPTION);
    CHECK(c_test_code_of(isoline_engine_options_set_limit(options, 0, 1)) == ISOLINE_ERROR_UNKNOWN_OPTION);
    CHECK(c_test_code_of(isoline_engine_options_set_feature(options, 9999, ISOLINE_FEATURE_ENABLED))
          == ISOLINE_ERROR_UNKNOWN_OPTION);
    {
        isoline_cpu_feature_t const unknown = 9999;
        CHECK(c_test_code_of(isoline_engine_options_set_cpu_features(
                  options, ISOLINE_CPU_FEATURES_EXPLICIT, &unknown, 1))
              == ISOLINE_ERROR_UNKNOWN_OPTION);
    }
    CHECK(isoline_limit_name(9999) == NULL);
    CHECK(isoline_feature_name(9999) == NULL);
    CHECK(isoline_feature_name(0) == NULL);
    isoline_engine_options_delete(options);
}

ISOLINE_TEST_CASE(limitOutOfRowRangeRefused)
{
    isoline_engine_options_t* const options = c_test_options();
    wasm_engine_t* engine = NULL;
    uint64_t value = 0;
    REQUIRE(options != NULL);
    /* A count of 32 bits takes nothing above UINT32_MAX; a 64-bit size takes anything. */
    CHECK(c_test_code_of(
              isoline_engine_options_set_limit(options, ISOLINE_LIMIT_MEMORIES, (uint64_t) UINT32_MAX + 1))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(
              isoline_engine_options_set_limit(options, ISOLINE_LIMIT_HOST_ROOTS, (uint64_t) 1 << 21))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(isoline_engine_options_set_limit(options, ISOLINE_LIMIT_MEMORIES, UINT32_MAX) == NULL);
    CHECK(isoline_engine_options_set_limit(options, ISOLINE_LIMIT_MEMORY_BYTES, UINT64_MAX) == NULL);
    /* The refused value left the limit as it was. */
    REQUIRE(isoline_engine_new(options, &engine) == NULL);
    CHECK(isoline_engine_limit(engine, ISOLINE_LIMIT_MEMORIES, &value) == NULL && value == UINT32_MAX);
    CHECK(isoline_engine_limit(engine, ISOLINE_LIMIT_HOST_ROOTS, &value) == NULL && value == 65536);
    CHECK(isoline_engine_limit(engine, ISOLINE_LIMIT_INSTANCE_BYTES, &value) == NULL && value == 1 << 30);
    CHECK(c_test_code_of(isoline_engine_limit(engine, 9999, &value)) == ISOLINE_ERROR_UNKNOWN_OPTION);
    wasm_engine_delete(engine);
    isoline_engine_options_delete(options);
}

ISOLINE_TEST_CASE(everyLimitRowSettable)
{
    isoline_limit_t const last = c_test_last_limit();
    isoline_engine_options_t* const options = c_test_options();
    wasm_engine_t* engine = NULL;
    isoline_limit_t limit = 0;
    REQUIRE(options != NULL);
    CHECK(last >= ISOLINE_LIMIT_INSTANCE_BYTES);
    for (limit = 1; limit <= last; ++limit)
        CHECK(isoline_engine_options_set_limit(options, limit, 1000 + limit) == NULL);
    REQUIRE(isoline_engine_new(options, &engine) == NULL);
    for (limit = 1; limit <= last; ++limit)
    {
        uint64_t value = 0;
        CHECK(isoline_engine_limit(engine, limit, &value) == NULL);
        CHECK(value == 1000 + limit);
    }
    wasm_engine_delete(engine);
    isoline_engine_options_delete(options);
}

ISOLINE_TEST_CASE(unknownValuesRefused)
{
    isoline_engine_options_t* const options = c_test_options();
    REQUIRE(options != NULL);
    CHECK(c_test_code_of(isoline_engine_options_set_engine(options, 99)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_engine_options_set_mode(options, 99)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_engine_options_set_feature_set(options, 99))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_engine_options_set_feature(options, ISOLINE_FEATURE_SIMD, 7))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_engine_options_set_cpu_features(options, 99, NULL, 0))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    {
        isoline_cpu_feature_t const feature = ISOLINE_CPU_FEATURE_LSE;
        CHECK(c_test_code_of(isoline_engine_options_set_cpu_features(
                  options, ISOLINE_CPU_FEATURES_BASELINE, &feature, 1))
              == ISOLINE_ERROR_INVALID_ARGUMENT);
    }
    CHECK(c_test_code_of(
              isoline_engine_options_set_cpu_features(options, ISOLINE_CPU_FEATURES_EXPLICIT, NULL, 1))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    isoline_engine_options_delete(options);
}

ISOLINE_TEST_CASE(unmetPrerequisiteRefused)
{
    isoline_engine_options_t* const options = c_test_options();
    wasm_engine_t* engine = NULL;
    isoline_error_t* error = NULL;
    isoline_feature_t feature = 0;
    REQUIRE(options != NULL);
    /* Relaxed SIMD builds on SIMD. */
    REQUIRE(isoline_engine_options_set_engine(options, ISOLINE_EXECUTION_ENGINE_INTERPRETER) == NULL);
    REQUIRE(isoline_engine_options_set_feature(options, ISOLINE_FEATURE_SIMD, ISOLINE_FEATURE_DISABLED)
            == NULL);
    REQUIRE(isoline_engine_options_set_feature(options, ISOLINE_FEATURE_RELAXED_SIMD, ISOLINE_FEATURE_ENABLED)
            == NULL);
    error = isoline_engine_new(options, &engine);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_UNMET_FEATURE_PREREQUISITE);
    CHECK(engine == NULL);
    CHECK(isoline_error_feature(error, &feature) && feature == ISOLINE_FEATURE_SIMD);
    CHECK(strcmp(isoline_feature_name(ISOLINE_FEATURE_SIMD), "simd") == 0);
    isoline_error_delete(error);
    /* Closing the set over its prerequisites admits it. */
    REQUIRE(isoline_engine_options_add_prerequisites(options) == NULL);
    CHECK(isoline_engine_new(options, &engine) == NULL);
    CHECK(engine != NULL);
    wasm_engine_delete(engine);
    isoline_engine_options_delete(options);
}

ISOLINE_TEST_CASE(unavailableEngineRefused)
{
    isoline_error_t* const availability = isoline_engine_availability(ISOLINE_EXECUTION_ENGINE_COMPILED);
    isoline_engine_options_t* const options = c_test_options();
    wasm_engine_t* engine = NULL;
    isoline_error_t* error = NULL;
    REQUIRE(options != NULL);
    CHECK(isoline_engine_availability(ISOLINE_EXECUTION_ENGINE_REFERENCE) == NULL);
    CHECK(isoline_engine_availability(ISOLINE_EXECUTION_ENGINE_INTERPRETER) == NULL);
    CHECK(c_test_code_of(isoline_engine_availability(99)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    REQUIRE(isoline_engine_options_set_engine(options, ISOLINE_EXECUTION_ENGINE_COMPILED) == NULL);
    error = isoline_engine_new(options, &engine);
    if (availability == NULL)
    {
        printf("skipped: the compiled engine is available on this host\n");
        CHECK(error == NULL);
        CHECK(isoline_engine_execution_engine(engine) == ISOLINE_EXECUTION_ENGINE_COMPILED);
    }
    else
    {
        CHECK(isoline_error_code(availability) == ISOLINE_ERROR_ENGINE_UNAVAILABLE);
        CHECK(isoline_error_code(error) == ISOLINE_ERROR_ENGINE_UNAVAILABLE);
        CHECK(isoline_error_detail(error) == isoline_error_detail(availability));
        CHECK(engine == NULL);
    }
    isoline_error_delete(error);
    isoline_error_delete(availability);
    wasm_engine_delete(engine);
    isoline_engine_options_delete(options);
}

ISOLINE_TEST_CASE(explicitCpuFeaturesMissingRefused)
{
    /* No CPU has both an x86-64 and an arm64 feature, so one of the two is always missing. */
    isoline_cpu_feature_t const features[] = { ISOLINE_CPU_FEATURE_SSE41, ISOLINE_CPU_FEATURE_CSSC };
    isoline_error_t* const availability = isoline_engine_availability(ISOLINE_EXECUTION_ENGINE_COMPILED);
    isoline_engine_options_t* const options = c_test_options();
    wasm_engine_t* engine = NULL;
    REQUIRE(options != NULL);
    REQUIRE(isoline_engine_options_set_engine(options, ISOLINE_EXECUTION_ENGINE_COMPILED) == NULL);
    REQUIRE(isoline_engine_options_set_cpu_features(options, ISOLINE_CPU_FEATURES_EXPLICIT, features, 2)
            == NULL);
    if (availability != NULL)
        printf("skipped: the compiled engine is unavailable on this host\n");
    else
    {
        CHECK(c_test_code_of(isoline_engine_new(options, &engine)) == ISOLINE_ERROR_CPU_FEATURES_MISSING);
        CHECK(engine == NULL);
        /* The baseline runs everywhere. */
        REQUIRE(isoline_engine_options_set_cpu_features(options, ISOLINE_CPU_FEATURES_BASELINE, NULL, 0)
                == NULL);
        CHECK(isoline_engine_new(options, &engine) == NULL);
        wasm_engine_delete(engine);
    }
    isoline_error_delete(availability);
    isoline_engine_options_delete(options);
}

ISOLINE_TEST_CASE(defaultEngineIsResolved)
{
    wasm_engine_t* const engine = wasm_engine_new();
    isoline_error_t* const availability = isoline_engine_availability(ISOLINE_EXECUTION_ENGINE_COMPILED);
    REQUIRE(engine != NULL);
    CHECK(
        isoline_engine_execution_engine(engine)
        == (availability == NULL ? ISOLINE_EXECUTION_ENGINE_COMPILED : ISOLINE_EXECUTION_ENGINE_INTERPRETER));
    CHECK(isoline_engine_execution_engine(NULL) == ISOLINE_EXECUTION_ENGINE_DEFAULT);
    isoline_error_delete(availability);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(configConsumedOnce)
{
    wasm_config_t* config = wasm_config_new();
    isoline_engine_options_t* const options = c_test_options();
    wasm_engine_t* engine = NULL;
    uint64_t value = 0;
    REQUIRE(config != NULL);
    REQUIRE(options != NULL);
    REQUIRE(isoline_engine_options_set_limit(options, ISOLINE_LIMIT_INSTANCES, 250000) == NULL);
    REQUIRE(isoline_config_set_engine_options(config, options) == NULL);
    /* The config holds a copy: what the options become later is not its. */
    REQUIRE(isoline_engine_options_set_limit(options, ISOLINE_LIMIT_INSTANCES, 7) == NULL);
    engine = wasm_engine_new_with_config(config);
    REQUIRE(engine != NULL);
    CHECK(isoline_engine_limit(engine, ISOLINE_LIMIT_INSTANCES, &value) == NULL && value == 250000);
    wasm_engine_delete(engine);

    /* A config whose engine is refused is consumed all the same. */
    config = wasm_config_new();
    REQUIRE(config != NULL);
    REQUIRE(isoline_engine_options_set_feature(options, ISOLINE_FEATURE_SIMD, ISOLINE_FEATURE_DISABLED)
            == NULL);
    REQUIRE(isoline_engine_options_set_feature(options, ISOLINE_FEATURE_RELAXED_SIMD, ISOLINE_FEATURE_ENABLED)
            == NULL);
    REQUIRE(isoline_config_set_engine_options(config, options) == NULL);
    CHECK(wasm_engine_new_with_config(config) == NULL);
    /* And NULL is a config of the defaults. */
    engine = wasm_engine_new_with_config(NULL);
    CHECK(engine != NULL);
    wasm_engine_delete(engine);
    wasm_config_delete(NULL);
    isoline_engine_options_delete(options);
}

ISOLINE_TEST_CASE(prepareThreadTokenNests)
{
    wasm_engine_t* const engine = wasm_engine_new();
    isoline_thread_preparation_t* first = NULL;
    isoline_thread_preparation_t* second = NULL;
    REQUIRE(engine != NULL);
    CHECK(isoline_engine_prepare_thread(engine, &first) == NULL);
    CHECK(isoline_engine_prepare_thread(engine, &second) == NULL);
    CHECK(first != NULL && second != NULL && first != second);
    /* Deleted in the order they were made, which is not the reverse. */
    isoline_thread_preparation_delete(first);
    isoline_thread_preparation_delete(second);
    isoline_thread_preparation_delete(NULL);
    CHECK(c_test_code_of(isoline_engine_prepare_thread(NULL, &first)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    wasm_engine_delete(engine);
}

ISOLINE_TEST_CASE(nullArgumentsRefused)
{
    isoline_engine_options_t* const options = c_test_options();
    wasm_engine_t* engine = NULL;
    uint64_t value = 0;
    isoline_feature_t feature = 0;
    isoline_limit_t limit = 0;
    REQUIRE(options != NULL);
    CHECK(c_test_code_of(isoline_engine_options_new(NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_engine_options_set_engine(NULL, ISOLINE_EXECUTION_ENGINE_DEFAULT))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_engine_options_set_limit(NULL, ISOLINE_LIMIT_MEMORIES, 1))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_engine_options_add_prerequisites(NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_engine_new(NULL, &engine)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_engine_new(options, NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_engine_limit(NULL, ISOLINE_LIMIT_MEMORIES, &value))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_config_set_engine_options(NULL, options)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(!isoline_error_feature(NULL, &feature));
    CHECK(!isoline_error_limit(NULL, &limit));
    CHECK(engine == NULL);
    isoline_engine_options_delete(NULL);
    wasm_engine_delete(NULL);
    isoline_engine_options_delete(options);
}

ISOLINE_TEST_CASE(engineMayOutliveOptions)
{
    isoline_engine_options_t* const options = c_test_options();
    wasm_engine_t* engine = NULL;
    uint64_t value = 0;
    REQUIRE(options != NULL);
    REQUIRE(isoline_engine_options_set_mode(options, ISOLINE_EXECUTION_MODE_DETERMINISTIC) == NULL);
    REQUIRE(isoline_engine_options_set_limit(options, ISOLINE_LIMIT_CALL_DEPTH, 20000) == NULL);
    REQUIRE(isoline_engine_new(options, &engine) == NULL);
    isoline_engine_options_delete(options);
    CHECK(isoline_engine_limit(engine, ISOLINE_LIMIT_CALL_DEPTH, &value) == NULL && value == 20000);
    CHECK(isoline_engine_limit(engine, ISOLINE_LIMIT_FOREIGN_OBJECTS, &value) == NULL && value == 1000000);
    wasm_engine_delete(engine);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
