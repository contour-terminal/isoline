/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Engines and their options: which engine runs a module's code, in which mode, with which proposals and CPU
 * features, and the limits every store of the engine keeps to unless the store overrides them.
 *
 * Options are an opaque object set key by key (isoline_engine_options_set_limit(options, ISOLINE_LIMIT_...,
 * value)), so that a new limit, feature or CPU feature is a new key, never a change of a struct's layout. A
 * key the library does not know is ISOLINE_ERROR_UNKNOWN_OPTION; a value outside what its key takes (a 32-bit
 * limit above UINT32_MAX, an engine that is no ISOLINE_EXECUTION_ENGINE_ constant) is
 * ISOLINE_ERROR_INVALID_ARGUMENT. The keys' numbers are stable: a key is never renumbered or reused, and new
 * keys are appended.
 *
 * An engine is made from options as the isoline command line makes one (`isoline run`), through the same
 * engine choice, so that both give an engine of one identity for the same choices: the published defaults,
 * the host's CPU features for the compiled engine, and explicit bounds checks (the only bounds the C API
 * offers; it installs no signal handler). wasm_engine_new() is an engine of the default options.
 *
 * An engine is reference-counted: a module or a store of it keeps it alive after wasm_engine_delete(). It may
 * be used from any thread.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <isoline/c/error.h>
#include <isoline/c/export.h>

/* After export.h, which gives wasm.h's WASM_API_EXTERN the C API's annotation. */
#include <wasm.h>

/** Which engine runs a module's code: one of the ISOLINE_EXECUTION_ENGINE_ constants. */
typedef uint8_t isoline_execution_engine_t;

/** The engines. */
enum isoline_execution_engine_enum
{
    /** The fastest engine this host runs: the compiled engine where it has a backend, else the interpreter.
     */
    ISOLINE_EXECUTION_ENGINE_DEFAULT,
    /** The reference interpreter: clarity and spec fidelity over speed. */
    ISOLINE_EXECUTION_ENGINE_REFERENCE,
    /** The interpreter, which runs code lowered from the module once, when it is loaded. */
    ISOLINE_EXECUTION_ENGINE_INTERPRETER,
    /** The compiler, which runs native code compiled from the module once, when it is loaded. */
    ISOLINE_EXECUTION_ENGINE_COMPILED,
};

/** How an engine computes what the specification leaves nondeterministic: an ISOLINE_EXECUTION_MODE_. */
typedef uint8_t isoline_execution_mode_t;

/** The modes. */
enum isoline_execution_mode_enum
{
    /** The host's own results, fastest. */
    ISOLINE_EXECUTION_MODE_PRODUCTION,
    /** One result on every host: canonical NaNs, fixed relaxed-SIMD results, deterministic budgets. */
    ISOLINE_EXECUTION_MODE_DETERMINISTIC,
};

/** A WebAssembly proposal: one of the ISOLINE_FEATURE_ constants. */
typedef uint32_t isoline_feature_t;

/** The proposals, in stable numbers; isoline_feature_name() gives each its repository's name. */
enum isoline_feature_enum
{
    ISOLINE_FEATURE_SIGN_EXTENSION = 1,           /**< sign-extension */
    ISOLINE_FEATURE_NONTRAPPING_FLOAT_TO_INT = 2, /**< nontrapping-float-to-int */
    ISOLINE_FEATURE_MULTI_VALUE = 3,              /**< multi-value */
    ISOLINE_FEATURE_REFERENCE_TYPES = 4,          /**< reference-types */
    ISOLINE_FEATURE_BULK_MEMORY = 5,              /**< bulk-memory */
    ISOLINE_FEATURE_SIMD = 6,                     /**< simd */
    ISOLINE_FEATURE_RELAXED_SIMD = 7,             /**< relaxed-simd */
    ISOLINE_FEATURE_TAIL_CALL = 8,                /**< tail-call */
    ISOLINE_FEATURE_EXTENDED_CONST = 9,           /**< extended-const */
    ISOLINE_FEATURE_FUNCTION_REFERENCES = 10,     /**< function-references */
    ISOLINE_FEATURE_MULTI_MEMORY = 11,            /**< multi-memory */
    ISOLINE_FEATURE_EXCEPTION_HANDLING = 12,      /**< exception-handling */
    ISOLINE_FEATURE_MEMORY64 = 13,                /**< memory64 */
    ISOLINE_FEATURE_BRANCH_HINTING = 14,          /**< branch-hinting */
    ISOLINE_FEATURE_ANNOTATIONS = 15,             /**< annotations */
    ISOLINE_FEATURE_WIDE_ARITHMETIC = 16,         /**< wide-arithmetic */
    ISOLINE_FEATURE_COMPACT_IMPORTS = 17,         /**< compact-imports */
    ISOLINE_FEATURE_CUSTOM_PAGE_SIZES = 18,       /**< custom-page-sizes */
    ISOLINE_FEATURE_THREADS = 19,                 /**< threads */
    ISOLINE_FEATURE_GARBAGE_COLLECTION = 20,      /**< gc */
};

/** Whether a proposal is on: an ISOLINE_FEATURE_ state constant. */
typedef uint8_t isoline_feature_state_t;

/** The states of a proposal. */
enum isoline_feature_state_enum
{
    ISOLINE_FEATURE_DISABLED, /**< Off. */
    ISOLINE_FEATURE_ENABLED,  /**< On. */
};

/** A named set of proposals: an ISOLINE_FEATURE_SET_ constant. */
typedef uint8_t isoline_feature_set_t;

/** The named sets. */
enum isoline_feature_set_enum
{
    /** WebAssembly 3.0: the default. */
    ISOLINE_FEATURE_SET_WASM3,
    /** Every proposal Isoline knows, those in no released standard yet included. */
    ISOLINE_FEATURE_SET_ALL,
};

/** A limit of a store: one of the ISOLINE_LIMIT_ constants. */
typedef uint32_t isoline_limit_t;

/**
 * The limits, in stable numbers; isoline_limit_name() names each. Every store of an engine keeps to its
 * engine's limits unless the store's options override them. A limit's unit and width are fixed: the counts
 * of 32 bits (call depth, nested invocations, memories, tables, instances, exceptions, tags, functions, host
 * roots) take no value above UINT32_MAX, host roots none above 2^20.
 */
enum isoline_limit_enum
{
    ISOLINE_LIMIT_CALL_DEPTH = 1,         /**< Wasm frames in progress at once. */
    ISOLINE_LIMIT_STACK_VALUES = 2,       /**< The static costs of the frames in progress. */
    ISOLINE_LIMIT_NESTED_INVOCATIONS = 3, /**< Invocations in progress at once, host-nested ones included. */
    ISOLINE_LIMIT_MEMORY_BYTES = 4,       /**< The bytes of every memory of the store together. */
    ISOLINE_LIMIT_TABLE_ELEMENTS = 5,     /**< The elements of every table of the store together. */
    ISOLINE_LIMIT_MEMORIES = 6,           /**< The memories of the store. */
    ISOLINE_LIMIT_TABLES = 7,             /**< The tables of the store. */
    ISOLINE_LIMIT_INSTANCES = 8,          /**< The module instances of the store. */
    ISOLINE_LIMIT_EXCEPTIONS = 9,         /**< The exceptions the store holds. */
    ISOLINE_LIMIT_EXCEPTION_VALUES = 10,  /**< The payload values of those exceptions together. */
    ISOLINE_LIMIT_TYPES = 11,             /**< The interned function types, weighted by their arity. */
    ISOLINE_LIMIT_TAGS = 12,              /**< The tags of the store. */
    ISOLINE_LIMIT_STEPS = 13,             /**< The steps of an outermost invocation. */
    ISOLINE_LIMIT_FUNCTIONS = 14,         /**< The functions of the store. */
    ISOLINE_LIMIT_GC_HEAP_BYTES = 15,     /**< The bytes the store's GC heap reserves. */
    ISOLINE_LIMIT_HOST_ROOTS = 16,        /**< The GC references the host holds at once. */
    /** The foreign objects (wasm_foreign_new) of the store: the C API's own limit, 1'000'000 by default. */
    ISOLINE_LIMIT_FOREIGN_OBJECTS = 17,
    /** The bytes of the records of the store's module instances and of what they define: 1 GiB by default. */
    ISOLINE_LIMIT_INSTANCE_BYTES = 18,
};

/** Whose CPU features the compiled engine's code may use: an ISOLINE_CPU_FEATURES_ constant. */
typedef uint8_t isoline_cpu_feature_choice_t;

/** The choices of CPU features. */
enum isoline_cpu_feature_choice_enum
{
    /** The host's, as its CPU reports them: the default, as `isoline run` chooses. */
    ISOLINE_CPU_FEATURES_HOST_PROBE,
    /** None beyond the architecture's baseline: code that runs on every CPU of the architecture. */
    ISOLINE_CPU_FEATURES_BASELINE,
    /** Exactly the features given; an engine whose CPU lacks one refuses
     * (ISOLINE_ERROR_CPU_FEATURES_MISSING). */
    ISOLINE_CPU_FEATURES_EXPLICIT,
};

/** An instruction-set extension the compiled engine's code may use: one of the ISOLINE_CPU_FEATURE_. */
typedef uint32_t isoline_cpu_feature_t;

/** The CPU features, in stable numbers, of every architecture. */
enum isoline_cpu_feature_enum
{
    ISOLINE_CPU_FEATURE_SSE41 = 1,         /**< x86-64 SSE4.1 */
    ISOLINE_CPU_FEATURE_SSE42 = 2,         /**< x86-64 SSE4.2 */
    ISOLINE_CPU_FEATURE_POPCNT = 3,        /**< x86-64 POPCNT */
    ISOLINE_CPU_FEATURE_LZCNT = 4,         /**< x86-64 LZCNT */
    ISOLINE_CPU_FEATURE_BMI1 = 5,          /**< x86-64 BMI1 */
    ISOLINE_CPU_FEATURE_BMI2 = 6,          /**< x86-64 BMI2 */
    ISOLINE_CPU_FEATURE_AVX = 7,           /**< x86-64 AVX */
    ISOLINE_CPU_FEATURE_AVX2 = 8,          /**< x86-64 AVX2 */
    ISOLINE_CPU_FEATURE_CSSC = 9,          /**< arm64 FEAT_CSSC */
    ISOLINE_CPU_FEATURE_LSE = 10,          /**< arm64 FEAT_LSE */
    ISOLINE_CPU_FEATURE_AVX512F = 11,      /**< x86-64 AVX-512 Foundation */
    ISOLINE_CPU_FEATURE_AVX512BW = 12,     /**< x86-64 AVX-512 BW */
    ISOLINE_CPU_FEATURE_AVX512VL = 13,     /**< x86-64 AVX-512 VL */
    ISOLINE_CPU_FEATURE_AVXVNNI = 14,      /**< x86-64 AVX-VNNI */
    ISOLINE_CPU_FEATURE_SSSE3 = 15,        /**< x86-64 SSSE3 */
    ISOLINE_CPU_FEATURE_FMA = 16,          /**< x86-64 FMA3 */
    ISOLINE_CPU_FEATURE_AVX512DQ = 17,     /**< x86-64 AVX-512 DQ */
    ISOLINE_CPU_FEATURE_AVX512VBMI = 18,   /**< x86-64 AVX-512 VBMI */
    ISOLINE_CPU_FEATURE_AVX512BITALG = 19, /**< x86-64 AVX-512 BITALG */
    ISOLINE_CPU_FEATURE_AVX512VNNI = 20,   /**< x86-64 AVX-512 VNNI */
    ISOLINE_CPU_FEATURE_GFNI = 21,         /**< x86-64 GFNI */
};

#if defined(__cplusplus)
extern "C"
{
#endif

    /** An engine's options: opaque, set key by key, copied by what reads them. */
    typedef struct isoline_engine_options_t isoline_engine_options_t;

    /** What an engine set up on a thread to run its code there (isoline_engine_prepare_thread()). */
    typedef struct isoline_thread_preparation_t isoline_thread_preparation_t;

    /**
     * Makes options of the defaults: the default engine, production mode, WebAssembly 3.0, the host's CPU
     * features, and the published limits.
     * @param outOptions Receives the options, owned by the caller.
     * @return NULL; or an error, @p outOptions untouched.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_engine_options_new(isoline_engine_options_t** outOptions) ISOLINE_NOEXCEPT;

    /** Deletes @p options; NULL is nothing to do. */
    ISOLINE_API void ISOLINE_CALL isoline_engine_options_delete(isoline_engine_options_t* options)
        ISOLINE_NOEXCEPT;

    /** Chooses the engine: an ISOLINE_EXECUTION_ENGINE_ constant, else INVALID_ARGUMENT. */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_options_set_engine(
        isoline_engine_options_t* options, isoline_execution_engine_t engine) ISOLINE_NOEXCEPT;

    /** Chooses the mode: an ISOLINE_EXECUTION_MODE_ constant, else INVALID_ARGUMENT. */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_options_set_mode(
        isoline_engine_options_t* options, isoline_execution_mode_t mode) ISOLINE_NOEXCEPT;

    /** Replaces the proposals with a named set: an ISOLINE_FEATURE_SET_ constant, else INVALID_ARGUMENT. */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_options_set_feature_set(
        isoline_engine_options_t* options, isoline_feature_set_t set) ISOLINE_NOEXCEPT;

    /**
     * Turns one proposal on or off. Its prerequisites are not touched: an engine whose proposals lack one
     * is refused (ISOLINE_ERROR_UNMET_FEATURE_PREREQUISITE) unless isoline_engine_options_add_prerequisites()
     * closes them.
     * @return NULL; UNKNOWN_OPTION for a feature the library does not know; INVALID_ARGUMENT for a state that
     *         is no ISOLINE_FEATURE_ state.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_engine_options_set_feature(isoline_engine_options_t* options,
                                       isoline_feature_t feature,
                                       isoline_feature_state_t state) ISOLINE_NOEXCEPT;

    /** Turns on every proposal an enabled one builds on. */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_engine_options_add_prerequisites(isoline_engine_options_t* options) ISOLINE_NOEXCEPT;

    /**
     * Sets one of the limits every store of the engine keeps to unless it overrides them.
     * @return NULL; UNKNOWN_OPTION for a limit the library does not know; INVALID_ARGUMENT for a value past
     *         the limit's width.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_options_set_limit(
        isoline_engine_options_t* options, isoline_limit_t limit, uint64_t value) ISOLINE_NOEXCEPT;

    /** Sets the most bytes a module may have: a larger one is refused before a byte of it is read. 64 MiB by
     * default. */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_options_set_module_byte_limit(
        isoline_engine_options_t* options, uint64_t bytes) ISOLINE_NOEXCEPT;

    /**
     * Chooses the CPU features the compiled engine's code may use. The other engines ignore them.
     * @param choice An ISOLINE_CPU_FEATURES_ constant.
     * @param features With ISOLINE_CPU_FEATURES_EXPLICIT, the features, @p count of them (NULL for none);
     *        with any other choice, NULL and 0.
     * @return NULL; INVALID_ARGUMENT for an unknown choice, for features given with another choice, or NULL
     *         with a nonzero @p count; UNKNOWN_OPTION for a feature the library does not know. On an error
     * the options are unchanged.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_engine_options_set_cpu_features(isoline_engine_options_t* options,
                                            isoline_cpu_feature_choice_t choice,
                                            isoline_cpu_feature_t const* features,
                                            size_t count) ISOLINE_NOEXCEPT;

    /**
     * Sets the key the engine seals serialized modules with and verifies them under
     * (isoline_module_serialize(), isoline_module_deserialize()): @p size must be 32 bytes, copied. Engines
     * of one key and one identity read each other's serialized modules; without a key an engine draws one at
     * random, so that its modules round-trip within the process. Keep the key where only the key holder reads
     * it (docs/cache.md).
     * @return NULL; INVALID_ARGUMENT for a NULL argument or a size other than 32.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_options_set_cache_key(
        isoline_engine_options_t* options, uint8_t const* key, size_t size) ISOLINE_NOEXCEPT;

    /**
     * Makes an engine of @p options.
     * @param options The options, read and not kept.
     * @param outEngine Receives the engine, owned by the caller (wasm_engine_delete()).
     * @return NULL; or UNMET_FEATURE_PREREQUISITE (isoline_error_feature() names the prerequisite missing),
     *         ENGINE_UNAVAILABLE for an engine this host or build cannot run, CPU_FEATURES_MISSING for
     *         explicit CPU features the host lacks, INVALID_ARGUMENT for a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_new(isoline_engine_options_t const* options,
                                                                 wasm_engine_t** outEngine) ISOLINE_NOEXCEPT;

    /**
     * Gives @p config a copy of @p options, which wasm_engine_new_with_config() makes its engine of; options
     * it held before are replaced.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_config_set_engine_options(
        wasm_config_t* config, isoline_engine_options_t const* options) ISOLINE_NOEXCEPT;

    /** Reads one of the limits of @p engine's stores into @p outValue: as isoline_engine_options_set_limit().
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_limit(wasm_engine_t const* engine,
                                                                   isoline_limit_t limit,
                                                                   uint64_t* outValue) ISOLINE_NOEXCEPT;

    /**
     * The engine that runs @p engine's code, as it was resolved: never ISOLINE_EXECUTION_ENGINE_DEFAULT,
     * except for NULL.
     */
    ISOLINE_API isoline_execution_engine_t ISOLINE_CALL
    isoline_engine_execution_engine(wasm_engine_t const* engine) ISOLINE_NOEXCEPT;

    /**
     * Whether @p engine can run on this host, in this build: NULL when it can, else the error an engine of it
     * would be refused with (ENGINE_UNAVAILABLE, its detail the reason).
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_availability(isoline_execution_engine_t engine)
        ISOLINE_NOEXCEPT;

    /**
     * Prepares the calling thread to run @p engine's code. The token is the caller's, kept on that thread and
     * deleted there after its last call into the engine's code. Tokens nest: deleting one, in any order,
     * leaves the thread prepared for the others. An engine of explicit bounds checks, the only bounds the C
     * API offers, needs nothing of a thread, and its token holds nothing.
     * @return NULL; or THREAD_PREPARATION_UNAVAILABLE.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_prepare_thread(
        wasm_engine_t const* engine, isoline_thread_preparation_t** outPreparation) ISOLINE_NOEXCEPT;

    /** Deletes @p preparation, on the thread it prepared; NULL is nothing to do. */
    ISOLINE_API void ISOLINE_CALL isoline_thread_preparation_delete(isoline_thread_preparation_t* preparation)
        ISOLINE_NOEXCEPT;

    /** The name of @p limit ("memory bytes"): a static string; NULL for a limit the library does not know. */
    ISOLINE_API const char* ISOLINE_CALL isoline_limit_name(isoline_limit_t limit) ISOLINE_NOEXCEPT;

    /** The name of @p feature ("simd"): a static string; NULL for a feature the library does not know. */
    ISOLINE_API const char* ISOLINE_CALL isoline_feature_name(isoline_feature_t feature) ISOLINE_NOEXCEPT;

    /**
     * The proposal @p error names: the prerequisite an UNMET_FEATURE_PREREQUISITE lacks, or the proposal a
     * DECODE or VALIDATION error needs enabled.
     * @return Whether it names one; @p outFeature is written only then.
     */
    ISOLINE_API bool ISOLINE_CALL isoline_error_feature(isoline_error_t const* error,
                                                        isoline_feature_t* outFeature) ISOLINE_NOEXCEPT;

    /**
     * The limit @p error names: the one a LIMIT_EXCEEDED would exceed.
     * @return Whether it names one; @p outLimit is written only then.
     */
    ISOLINE_API bool ISOLINE_CALL isoline_error_limit(isoline_error_t const* error,
                                                      isoline_limit_t* outLimit) ISOLINE_NOEXCEPT;

#if defined(__cplusplus)
}
#endif
