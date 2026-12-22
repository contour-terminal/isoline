/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Components: loaded by an engine, their imports and exports described, shared between stores and threads.
 *
 * A component is loaded with an engine and options: the gated features it may use and the caps enforced on
 * it, each set by key (an ISOLINE_COMPONENT_FEATURE_ or ISOLINE_COMPONENT_LIMIT_ constant), and optionally an
 * AOT cache its embedded core modules are compiled through. Loading decodes and validates the whole component
 * before any core module is loaded, then loads each once. A component is immutable: any thread may read it,
 * and a store of an engine of the same identity may instantiate it.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <isoline/c/cache.h>
#include <isoline/c/component_value.h>
#include <isoline/c/engine.h>
#include <isoline/c/error.h>
#include <isoline/c/export.h>
#include <isoline/c/store.h>

/* After export.h, which gives wasm.h's WASM_API_EXTERN the C API's annotation. */
#include <wasm.h>

/** A gated feature of the component model: one of the ISOLINE_COMPONENT_FEATURE_ constants. */
typedef uint32_t isoline_component_feature_t;

/**
 * The gated features of the component model, in stable numbers; isoline_component_feature_name() gives each
 * its name as wasm-tools' --features flag spells it. Options start with WASI 0.3's: async, map and
 * implements.
 */
enum isoline_component_feature_enum
{
    ISOLINE_COMPONENT_FEATURE_ASYNC = 1,                      /**< Async functions, streams and futures. */
    ISOLINE_COMPONENT_FEATURE_MAP = 2,                        /**< The map type. */
    ISOLINE_COMPONENT_FEATURE_IMPLEMENTS = 3,                 /**< implements and external ids. */
    ISOLINE_COMPONENT_FEATURE_VALUES = 4,                     /**< Value imports and exports. */
    ISOLINE_COMPONENT_FEATURE_NESTED_NAMESPACES = 5,          /**< Nested namespaces in names. */
    ISOLINE_COMPONENT_FEATURE_MORE_ASYNC_BUILTINS = 6,        /**< The later async built-ins. */
    ISOLINE_COMPONENT_FEATURE_STACKFUL_ASYNC = 7,             /**< Stackful async lifts. */
    ISOLINE_COMPONENT_FEATURE_THREADING = 8,                  /**< Component threads. */
    ISOLINE_COMPONENT_FEATURE_SHARED_THREADING = 9,           /**< Shared-everything threads. */
    ISOLINE_COMPONENT_FEATURE_FIXED_LENGTH_LISTS = 10,        /**< Fixed-length lists. */
    ISOLINE_COMPONENT_FEATURE_ERROR_CONTEXT = 11,             /**< Error contexts. */
    ISOLINE_COMPONENT_FEATURE_CANONICAL_INTERFACE_NAMES = 12, /**< Canonical interface names. */
    ISOLINE_COMPONENT_FEATURE_MEMORY64 = 13,                  /**< 64-bit memories in the canonical ABI. */
    ISOLINE_COMPONENT_FEATURE_GETTERS_SETTERS = 14,           /**< Getters and setters. */
    ISOLINE_COMPONENT_FEATURE_FORWARD = 15,                   /**< Forwarded built-ins. */
};

/** A cap of the component model: one of the ISOLINE_COMPONENT_LIMIT_ constants. */
typedef uint32_t isoline_component_limit_t;

/**
 * The caps enforced on a component and the stores that instantiate it, in stable numbers;
 * isoline_component_limit_name() names each. A cap's width is fixed: the byte caps and the fiber caps take
 * 64 bits, every other cap no value above UINT32_MAX.
 */
enum isoline_component_limit_enum
{
    ISOLINE_COMPONENT_LIMIT_COMPONENT_BYTES = 1,      /**< Bytes of one encoded component. */
    ISOLINE_COMPONENT_LIMIT_NESTING = 2,              /**< Scopes open at once. */
    ISOLINE_COMPONENT_LIMIT_TYPE_DEPTH = 3,           /**< Nesting depth of one type. */
    ISOLINE_COMPONENT_LIMIT_TYPE_SIZE = 4,            /**< Effective size of one type. */
    ISOLINE_COMPONENT_LIMIT_TYPES = 5,                /**< Types of one component. */
    ISOLINE_COMPONENT_LIMIT_DEFINITIONS = 6,          /**< Definitions of one component. */
    ISOLINE_COMPONENT_LIMIT_DECODED_ITEMS = 7,        /**< Items of one decoded component. */
    ISOLINE_COMPONENT_LIMIT_NAME_BYTES = 8,           /**< Bytes of one name. */
    ISOLINE_COMPONENT_LIMIT_CORE_INSTANCES = 9,       /**< Core instances of one store. */
    ISOLINE_COMPONENT_LIMIT_COMPONENT_INSTANCES = 10, /**< Component instances of one store. */
    ISOLINE_COMPONENT_LIMIT_INSTANTIATION_STEPS = 11, /**< Plan steps of one instantiation. */
    ISOLINE_COMPONENT_LIMIT_RESOURCE_TYPES = 12,      /**< Runtime resource types of one store. */
    ISOLINE_COMPONENT_LIMIT_HANDLES = 13,             /**< Handle slots of one store. */
    ISOLINE_COMPONENT_LIMIT_LIVE_VALUE_BYTES = 14,    /**< Host bytes of the live values of one store. */
    ISOLINE_COMPONENT_LIMIT_SUBTYPING_STEPS = 15,     /**< Steps of one type relation. */
    ISOLINE_COMPONENT_LIMIT_SUBSTITUTED_TYPES = 16,   /**< Units of one arena's resource substitutions. */
    ISOLINE_COMPONENT_LIMIT_MODULES = 17,             /**< Core modules of one component. */
    ISOLINE_COMPONENT_LIMIT_COMPONENTS = 18,          /**< Nested components of one component. */
    ISOLINE_COMPONENT_LIMIT_INSTANCES = 19,           /**< Instances of one component. */
    ISOLINE_COMPONENT_LIMIT_FUNCTIONS = 20,           /**< Functions of one component. */
    ISOLINE_COMPONENT_LIMIT_EXPORTS = 21,             /**< Exports of one component. */
    ISOLINE_COMPONENT_LIMIT_CORE_TABLES = 22,         /**< Core tables of one component. */
    ISOLINE_COMPONENT_LIMIT_CORE_MEMORIES = 23,       /**< Core memories of one component. */
    ISOLINE_COMPONENT_LIMIT_CORE_GLOBALS = 24,        /**< Core globals of one component. */
    ISOLINE_COMPONENT_LIMIT_CORE_TAGS = 25,           /**< Core tags of one component. */
    ISOLINE_COMPONENT_LIMIT_CORE_MATCHING_STEPS = 26, /**< Steps of one validation's core matching. */
    ISOLINE_COMPONENT_LIMIT_NESTED_CALLS = 27,        /**< Invocations of one store in progress at once. */
    ISOLINE_COMPONENT_LIMIT_HOST_OWNS = 28,           /**< Owns the host holds in one store. */
    ISOLINE_COMPONENT_LIMIT_THREADS = 29,             /**< Live component threads of one store. */
    ISOLINE_COMPONENT_LIMIT_FIBER_HOST_RESERVE = 30,  /**< Host stack bytes each fiber reserves. */
    ISOLINE_COMPONENT_LIMIT_FIBER_STACK_BYTES = 31,   /**< Host reserves of one store's fiber stacks. */
};

/** Whether a component store runs guest code: one of the ISOLINE_STORE_ lockdown constants. */
typedef uint8_t isoline_lockdown_state_t;

/** A component store's lockdown states. */
enum isoline_lockdown_state_enum
{
    ISOLINE_STORE_LIVE,        /**< Its guests run. */
    ISOLINE_STORE_LOCKED_DOWN, /**< A trap, an interrupt or a failure locked it down: no guest code of it
                                  runs. */
};

#if defined(__cplusplus)
extern "C"
{
#endif

    /** A loaded component, owned by its receiver; immutable, so any thread may read it. */
    typedef struct isoline_component_t isoline_component_t;

    /** How components are loaded: features, caps and a cache, set key by key. */
    typedef struct isoline_component_options_t isoline_component_options_t;

    /**
     * New options: WASI 0.3's features (async, map, implements), the default caps, and no cache.
     * @param outOptions Receives them, owned by the caller.
     * @return NULL; or INVALID_ARGUMENT for a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_options_new(isoline_component_options_t** outOptions) ISOLINE_NOEXCEPT;

    /** Deletes @p options; NULL is nothing to do. */
    ISOLINE_API void ISOLINE_CALL isoline_component_options_delete(isoline_component_options_t* options)
        ISOLINE_NOEXCEPT;

    /**
     * Turns a gated feature on or off.
     * @return NULL; UNKNOWN_OPTION for a feature key the library does not know; INVALID_ARGUMENT for a state
     *         that is no ISOLINE_FEATURE_ state, or a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_options_set_feature(isoline_component_options_t* options,
                                          isoline_component_feature_t feature,
                                          isoline_feature_state_t state) ISOLINE_NOEXCEPT;

    /**
     * Sets a cap.
     * @return NULL; UNKNOWN_OPTION for a cap key the library does not know; INVALID_ARGUMENT for a value past
     *         the cap's width, or a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_options_set_limit(isoline_component_options_t* options,
                                        isoline_component_limit_t limit,
                                        uint64_t value) ISOLINE_NOEXCEPT;

    /**
     * Compiles the embedded core modules of the components loaded with @p options through @p cache, on the
     * compiled engine; the other engines load them without it. A cache that fails to serve a module loads it
     * without the cache.
     * @param cache Borrowed: it must outlive every load made with these options; NULL is no cache.
     * @return NULL; or INVALID_ARGUMENT for NULL options.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_options_set_cache(
        isoline_component_options_t* options, isoline_cache_t* cache) ISOLINE_NOEXCEPT;

    /**
     * Loads a component: its size is checked against ISOLINE_COMPONENT_LIMIT_COMPONENT_BYTES before a byte
     * of it is read; then it is decoded and validated whole, and only then is each embedded core module
     * loaded.
     * @param engine The engine its core modules are for.
     * @param options How it is loaded; NULL is the defaults of isoline_component_options_new().
     * @param bytes Its bytes; NULL only with @p size 0. Not referenced after the call.
     * @param outComponent Receives it, owned by the caller.
     * @return NULL; or COMPONENT_DECODE, COMPONENT_VALIDATION, CORE_MODULE_LOAD (its message names the core
     *         module's ordinal, its cause what refused it), ENGINE_MISMATCH, INVALID_ARGUMENT.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_new(wasm_engine_t* engine,
                          isoline_component_options_t const* options,
                          uint8_t const* bytes,
                          size_t size,
                          isoline_component_t** outComponent) ISOLINE_NOEXCEPT;

    /** Deletes @p component; NULL is nothing to do. Stores that instantiated it keep what they need of it. */
    ISOLINE_API void ISOLINE_CALL isoline_component_delete(isoline_component_t* component) ISOLINE_NOEXCEPT;

    /** The imports of the component, in definition order; 0 for NULL. */
    ISOLINE_API size_t ISOLINE_CALL isoline_component_import_count(isoline_component_t const* component)
        ISOLINE_NOEXCEPT;

    /** The exports of the component, in definition order; 0 for NULL. */
    ISOLINE_API size_t ISOLINE_CALL isoline_component_export_count(isoline_component_t const* component)
        ISOLINE_NOEXCEPT;

    /**
     * The name of import @p index.
     * @param outName Receives the name, UTF-8 and not NUL-terminated, valid while the component lives.
     * @param outLength Receives its length in bytes.
     * @return NULL; OUT_OF_BOUNDS for an index past the imports; INVALID_ARGUMENT for a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_import_name(isoline_component_t const* component,
                                  size_t index,
                                  char const** outName,
                                  size_t* outLength) ISOLINE_NOEXCEPT;

    /** The name of export @p index, as isoline_component_import_name() gives an import's. */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_export_name(isoline_component_t const* component,
                                  size_t index,
                                  char const** outName,
                                  size_t* outLength) ISOLINE_NOEXCEPT;

    /**
     * The SHA-256 of the component's bytes: equal for equal bytes.
     * @param outHash Receives the 32 bytes; left untouched for a NULL component.
     */
    ISOLINE_API void ISOLINE_CALL isoline_component_hash(isoline_component_t const* component,
                                                         uint8_t outHash[32]) ISOLINE_NOEXCEPT;

    /** The name of @p feature as wasm-tools' --features flag spells it, a static string; NULL for a key the
     * library does not know. */
    ISOLINE_API char const* ISOLINE_CALL isoline_component_feature_name(isoline_component_feature_t feature)
        ISOLINE_NOEXCEPT;

    /** The name of @p limit, a static string; NULL for a key the library does not know. */
    ISOLINE_API char const* ISOLINE_CALL isoline_component_limit_name(isoline_component_limit_t limit)
        ISOLINE_NOEXCEPT;

    /** Definitions a component's imports are satisfied with. */
    typedef struct isoline_component_linker_t isoline_component_linker_t;

    /** How a component store is made: its caps, set key by key. */
    typedef struct isoline_component_store_options_t isoline_component_store_options_t;

    /**
     * A store of component instances, owned by its receiver: one thread at a time, its interrupt from any.
     * Its instances and functions refer to it weakly: once it is deleted they are refused (STORE_DELETED).
     * Deleted while one of its calls runs (from a host function), it ends when the outermost call returns.
     */
    typedef struct isoline_component_store_t isoline_component_store_t;

    /** An instance of a component in a store, owned by its receiver. */
    typedef struct isoline_component_instance_t isoline_component_instance_t;

    /** A function an instance exports, owned by its receiver. */
    typedef struct isoline_component_func_t isoline_component_func_t;

    /**
     * A linker with no definitions, of @p options' features and caps (NULL: the defaults).
     * @param outLinker Receives it, owned by the caller.
     * @return NULL; or INVALID_ARGUMENT for a NULL out pointer.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_linker_new(
        isoline_component_options_t const* options, isoline_component_linker_t** outLinker) ISOLINE_NOEXCEPT;

    /**
     * Defines the core module @p module at the import name @p name (UTF-8, @p nameLength bytes).
     * @return NULL; or INVALID_ARGUMENT for a name defined already, one that is no import name, or a NULL
     *         argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_linker_define_module(isoline_component_linker_t* linker,
                                           char const* name,
                                           size_t nameLength,
                                           wasm_module_t const* module) ISOLINE_NOEXCEPT;

    /** Deletes @p linker; NULL is nothing to do. Stores keep what they bound of it. */
    ISOLINE_API void ISOLINE_CALL isoline_component_linker_delete(isoline_component_linker_t* linker)
        ISOLINE_NOEXCEPT;

    /**
     * New store options: the default caps.
     * @param outOptions Receives them, owned by the caller.
     * @return NULL; or INVALID_ARGUMENT for a NULL out pointer.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_store_options_new(isoline_component_store_options_t** outOptions) ISOLINE_NOEXCEPT;

    /** Deletes @p options; NULL is nothing to do. */
    ISOLINE_API void ISOLINE_CALL
    isoline_component_store_options_delete(isoline_component_store_options_t* options) ISOLINE_NOEXCEPT;

    /**
     * Sets a cap of the store: its values' live bytes, handles, threads, nested calls and the rest.
     * @return NULL; UNKNOWN_OPTION for a cap key the library does not know; INVALID_ARGUMENT for a value past
     *         the cap's width, or a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_store_options_set_limit(isoline_component_store_options_t* options,
                                              isoline_component_limit_t limit,
                                              uint64_t value) ISOLINE_NOEXCEPT;

    /**
     * An empty, live store of @p engine; every store runs its own loop, which a synchronous call of an async
     * export drives inside the call.
     * @param options Its caps; NULL is the defaults.
     * @param outStore Receives it, owned by the caller.
     * @return NULL; INVALID_ARGUMENT for caps that would refuse every thread the store makes (its message
     * says which), or a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_store_new(wasm_engine_t* engine,
                                isoline_component_store_options_t const* options,
                                isoline_component_store_t** outStore) ISOLINE_NOEXCEPT;

    /**
     * Deletes @p store: its instances, functions and argument builders are refused from now on. Called from
     * inside one of its calls, the store ends once the outermost call returned. NULL is nothing to do.
     */
    ISOLINE_API void ISOLINE_CALL isoline_component_store_delete(isoline_component_store_t* store)
        ISOLINE_NOEXCEPT;

    /**
     * A handle to the store's interrupt (store.h's isoline_interrupt_handle_t): interrupting stops the call
     * running in the store, which then traps INTERRUPTED and locks the store down. It outlives the store.
     * @return It, owned by the caller; NULL for a NULL or deleted store.
     */
    ISOLINE_API isoline_interrupt_handle_t* ISOLINE_CALL
    isoline_component_store_interrupt_handle(isoline_component_store_t const* store) ISOLINE_NOEXCEPT;

    /** Whether @p store is locked down; ISOLINE_STORE_LOCKED_DOWN for a NULL or deleted store. */
    ISOLINE_API isoline_lockdown_state_t ISOLINE_CALL
    isoline_component_store_lockdown_state(isoline_component_store_t const* store) ISOLINE_NOEXCEPT;

    /**
     * Instantiates @p component in @p store with @p linker's definitions; a start function runs.
     * @param outInstance Receives the instance, owned by the caller.
     * @return NULL; or UNSATISFIED_IMPORT, IMPORT_TYPE_MISMATCH, FOREIGN_INSTANCE (each naming the import),
     *         ENGINE_MISMATCH, INSTANTIATION_FAILURE (the store may be locked down), REENTRANT_CALL from
     * inside one of the store's calls, STORE_DELETED, INVALID_ARGUMENT.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_instantiate(isoline_component_store_t* store,
                                  isoline_component_t const* component,
                                  isoline_component_linker_t const* linker,
                                  isoline_component_instance_t** outInstance) ISOLINE_NOEXCEPT;

    /** Deletes @p instance; NULL is nothing to do. Its functions stay callable while the store lives. */
    ISOLINE_API void ISOLINE_CALL isoline_component_instance_delete(isoline_component_instance_t* instance)
        ISOLINE_NOEXCEPT;

    /**
     * The function @p instance exports at @p path (export names joined by `#`: `api#run`).
     * @param outFunc Receives it, owned by the caller.
     * @return NULL; INVALID_ARGUMENT for no function at @p path, or a NULL argument; STORE_DELETED.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_instance_func(isoline_component_instance_t const* instance,
                                    char const* path,
                                    size_t pathLength,
                                    isoline_component_func_t** outFunc) ISOLINE_NOEXCEPT;

    /** Deletes @p func; NULL is nothing to do. */
    ISOLINE_API void ISOLINE_CALL isoline_component_func_delete(isoline_component_func_t* func)
        ISOLINE_NOEXCEPT;

    /**
     * A builder of @p func's arguments, one root per parameter, charged to its store's live-bytes budget. It
     * keeps the store's state alive while it lives.
     * @param outBuilder Receives it, owned by the caller (isoline_component_value_builder_delete()).
     * @return NULL; STORE_DELETED; INVALID_ARGUMENT for a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_func_arguments(isoline_component_func_t const* func,
                                     isoline_component_value_builder_t** outBuilder) ISOLINE_NOEXCEPT;

    /**
     * Calls @p func synchronously with @p arguments, which it lends. An async export runs its store's loop
     * inside the call; one that cannot progress traps (deadlock detected). The thread is prepared for the
     * engine for the call's length, as isoline_engine_prepare_thread() prepares it.
     * @param arguments Built by isoline_component_func_arguments() of this function.
     * @param outResults Receives the results, one root per result, owned by the caller; NULL when it trapped.
     * @param outTrap Receives how the call ended abruptly, owned by the caller (isoline_trap_failure():
     *        TRAP, INTERRUPTED, HOST_FAILURE, LOCKED_DOWN with no guest entry, STORE_DELETED), else NULL;
     * when NULL, an abrupt end is an error of code CALL holding the trap (isoline_error_trap()).
     * @return NULL; VALUE_TYPE_MISMATCH for arguments built for another function or not of its types;
     *         STORE_DELETED; THREAD_PREPARATION_UNAVAILABLE; INVALID_ARGUMENT for a NULL argument; CALL.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_func_call(isoline_component_func_t const* func,
                                isoline_component_values_t const* arguments,
                                isoline_component_values_t** outResults,
                                wasm_trap_t** outTrap) ISOLINE_NOEXCEPT;

#if defined(__cplusplus)
}
#endif
