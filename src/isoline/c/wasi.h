/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The WASI 0.3 host: what a guest is granted, how the host is configured, and the stores it serves.
 *
 * A WASI host (isoline_wasi_host_t) owns its event loop, the pool its blocking calls run on (or the
 * embedder's executor, which replaces the pool), and the native services: the file system, the clocks, the
 * random sources and the standard streams. It defines WASI's interfaces on a linker
 * (isoline_wasi_host_define()) and serves stores made for it (isoline_component_store_new_wasi()), each with
 * its own grants. A WASI store is driven on the host's loop: isoline_wasi_host_run_until() turns the loop and
 * the store's own loop in turn, waking when either has work; isoline_component_store_run_until() refuses a
 * WASI store. While the host's loop runs on one thread, every call into its stores from another is refused
 * (REENTRANT_CALL).
 *
 * Grants are capabilities: a guest gets its arguments, standard streams, clocks and randomness, and nothing
 * else it is not given (no directory, no environment variable). The network is the host's: every connect,
 * bind, listen and lookup of its guests, and every dial of wasi:http's client, passes its rules, which deny
 * everything by default.
 *
 * Standard streams are, each by itself, nothing (ISOLINE_STDIO_NULL, the default), the process's own
 * (ISOLINE_STDIO_INHERIT), or the embedder's callbacks (ISOLINE_STDIO_CALLBACK), which run on the thread
 * driving the host, inside isoline_wasi_host_run_until(), and must not block: a read that has nothing answers
 * ISOLINE_STDIO_READ_WOULD_BLOCK, and the guest's read waits until isoline_wasi_host_input_ready().
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <isoline/c/async.h>
#include <isoline/c/component.h>
#include <isoline/c/error.h>
#include <isoline/c/export.h>

/* After export.h, which gives wasm.h's WASM_API_EXTERN the C API's annotation. */
#include <wasm.h>

/** What a guest is granted: arguments, environment variables and directories, built by appending. */
typedef struct isoline_wasi_grants_t isoline_wasi_grants_t;

/** What a guest may do in a granted directory: one of the ISOLINE_DIRECTORY_ constants. */
typedef uint8_t isoline_directory_access_t;

/** The access of a directory grant. */
enum isoline_directory_access_enum
{
    ISOLINE_DIRECTORY_READ_ONLY,  /**< Read files and directories. */
    ISOLINE_DIRECTORY_READ_WRITE, /**< Read, write and change the directory. */
};

/** A standard stream: one of the ISOLINE_STDIO_ stream constants. */
typedef uint8_t isoline_stdio_stream_t;

/** The standard streams. */
enum isoline_stdio_stream_enum
{
    ISOLINE_STDIO_INPUT,  /**< Standard input. */
    ISOLINE_STDIO_OUTPUT, /**< Standard output. */
    ISOLINE_STDIO_ERROR,  /**< Standard error. */
};

/** What a standard stream is: one of the ISOLINE_STDIO_ mode constants. */
typedef uint8_t isoline_stdio_mode_t;

/** The modes of a standard stream. */
enum isoline_stdio_mode_enum
{
    ISOLINE_STDIO_NULL,     /**< Nothing: input ends at once, output is dropped. The default. */
    ISOLINE_STDIO_INHERIT,  /**< The process's own stream. */
    ISOLINE_STDIO_CALLBACK, /**< The embedder's callbacks (isoline_wasi_options_set_stdio_callbacks()). */
};

/** What a standard input callback read: one of the ISOLINE_STDIO_READ_ constants. */
typedef uint8_t isoline_stdio_read_t;

/** The answers of a standard input callback. */
enum isoline_stdio_read_enum
{
    ISOLINE_STDIO_READ_DATA,        /**< It wrote *outLength bytes, at least one. */
    ISOLINE_STDIO_READ_END,         /**< The input ended. */
    ISOLINE_STDIO_READ_WOULD_BLOCK, /**< Nothing now: the read waits for isoline_wasi_host_input_ready(). */
    ISOLINE_STDIO_READ_ERROR,       /**< The input failed: the guest's stream reports an error. */
};

/**
 * Reads standard input for a guest, on the thread driving the host, without blocking.
 * @param buffer Where the bytes go, @p capacity of them, at least one.
 * @param outLength Receives how many it wrote, for ISOLINE_STDIO_READ_DATA.
 * @return What it read.
 */
typedef isoline_stdio_read_t(ISOLINE_CALL* isoline_stdio_read_callback_t)(void* context,
                                                                          uint8_t* buffer,
                                                                          size_t capacity,
                                                                          size_t* outLength);

/** Takes what a guest wrote to standard output or error, on the thread driving the host, without blocking. */
typedef void(ISOLINE_CALL* isoline_stdio_write_callback_t)(void* context,
                                                           isoline_stdio_stream_t stream,
                                                           uint8_t const* bytes,
                                                           size_t length);

/** A cap of the WASI host: one of the ISOLINE_WASI_LIMIT_ constants. */
typedef uint32_t isoline_wasi_limit_t;

/** The caps of a WASI host. Their numbers are stable. */
enum isoline_wasi_limit_enum
{
    ISOLINE_WASI_LIMIT_READ_CHUNK = 1,                 /**< Bytes one stream read takes. */
    ISOLINE_WASI_LIMIT_RANDOM_BYTES_PER_CALL = 2,      /**< Bytes one get-random-bytes returns. */
    ISOLINE_WASI_LIMIT_DIRECTORY_ENTRIES_PER_READ = 3, /**< Entries one directory read takes. */
    ISOLINE_WASI_LIMIT_ARGUMENT_BYTES = 4,             /**< The arguments' bytes together. */
    ISOLINE_WASI_LIMIT_ENVIRONMENT_BYTES = 5,          /**< The environment's names and values together. */
    ISOLINE_WASI_LIMIT_PREOPENS = 6,                   /**< Directories granted. */
    ISOLINE_WASI_LIMIT_STDIN_REMAINDER = 7,            /**< Standard input read but not yet taken. */
    ISOLINE_WASI_LIMIT_OUTPUT_BACKLOG = 8,             /**< Output bytes queued and not yet written. */
    ISOLINE_WASI_LIMIT_SOCKETS = 9,                    /**< Sockets a store holds at once. */
    ISOLINE_WASI_LIMIT_PENDING_LOOKUPS = 10,           /**< A store's name lookups not yet answered. */
    ISOLINE_WASI_LIMIT_IN_FLIGHT_LOOKUPS = 11,         /**< The host's name lookups in flight at once. */
    ISOLINE_WASI_LIMIT_LISTEN_BACKLOG = 12,            /**< The largest listen backlog. */
    /** A UDP socket's operations queued per direction. */
    ISOLINE_WASI_LIMIT_QUEUED_DATAGRAM_OPERATIONS = 13,
    ISOLINE_WASI_LIMIT_HTTP_HOST_BYTES = 14, /**< Host bytes a store's wasi:http objects hold. */
    /** Threads of the host's blocking pool: 2 by default, 2 at least. */
    ISOLINE_WASI_LIMIT_BLOCKING_THREADS = 15,
    ISOLINE_WASI_LIMIT_STREAM_HOST_BYTES = 16, /**< Host bytes a store's streams hold. */
};

/** How a WASI host is made: its caps, standard streams and blocking executor, set key by key. */
typedef struct isoline_wasi_options_t isoline_wasi_options_t;

/** A WASI host: its loop, its blocking executor and the native services, shared by every store it serves. */
typedef struct isoline_wasi_host_t isoline_wasi_host_t;

/** A blocking call the host hands to the embedder's executor, run once by isoline_blocking_work_run(). */
typedef struct isoline_blocking_work_t isoline_blocking_work_t;

/**
 * Hands @p work to the embedder's executor, from any thread: the embedder runs it once, on a thread of its
 * own (never the one driving the host while it does), with isoline_blocking_work_run(), or lets it go with
 * isoline_blocking_work_delete(). It must not call into Isoline otherwise.
 */
typedef void(ISOLINE_CALL* isoline_blocking_submit_callback_t)(void* context, isoline_blocking_work_t* work);

/** What a network rule admits: one of the ISOLINE_NETWORK_ constants. */
typedef uint8_t isoline_network_operation_t;

/** The operations a network rule admits. */
enum isoline_network_operation_enum
{
    ISOLINE_NETWORK_CONNECT, /**< A TCP or UDP connect, a UDP send to an explicit remote, an HTTP dial. */
    ISOLINE_NETWORK_BIND,    /**< A bind, the implicit one of an unbound listen included. */
    ISOLINE_NETWORK_LISTEN,  /**< A listen, on the address the socket is bound to. */
};

/** What outgoing https trusts: one of the ISOLINE_TLS_TRUST_ constants. */
typedef uint8_t isoline_tls_trust_t;

/** The trust of outgoing https. */
enum isoline_tls_trust_enum
{
    ISOLINE_TLS_TRUST_SYSTEM, /**< The operating system's trust store: the default. */
    ISOLINE_TLS_TRUST_NONE,   /**< Nothing: an https request fails with configuration-error. */
    ISOLINE_TLS_TRUST_FILE,   /**< The certificates of one PEM bundle. */
};

/** How a command's run ended: one of the ISOLINE_COMMAND_ constants. */
typedef uint8_t isoline_command_end_t;

/** The ends of isoline_wasi_run_command(). */
enum isoline_command_end_enum
{
    ISOLINE_COMMAND_RETURNED,       /**< `run` returned: exit_code is 0 for `ok`, 1 for `err`. */
    ISOLINE_COMMAND_EXIT_REQUESTED, /**< The guest asked to exit (wasi:cli/exit): exit_code is its status. */
    ISOLINE_COMMAND_TRAPPED, /**< The guest trapped or was interrupted: exit_code is 134, the trap given. */
    ISOLINE_COMMAND_HOST_FAILURE, /**< A host function failed: the trap is given; exit_code is 1. */
    ISOLINE_COMMAND_NO_RESULT,    /**< `run` resolved without a result and without asking to exit: 1. */
    ISOLINE_COMMAND_STUCK,        /**< `run` waits for nothing that can happen: exit_code is 1. */
    ISOLINE_COMMAND_TIMED_OUT,    /**< The timeout passed first; the run is let go. */
};

/**
 * What a command's run ended in, written by isoline_wasi_run_command().
 *
 * Size first: a caller sets struct_size to sizeof(isoline_command_outcome_t) of the header it was built with.
 * The library accepts any struct_size from 9 (struct_size and end) up to 4096; any other is INVALID_ARGUMENT.
 * It writes only the fields that fit whole in struct_size, so a caller built against an older header gets the
 * prefix it knows; bytes past the library's fields, up to struct_size, are zeroed.
 */
typedef struct isoline_command_outcome_t
{
    size_t struct_size;        /**< sizeof(isoline_command_outcome_t), as the caller was built with it. */
    isoline_command_end_t end; /**< How the run ended. */
    uint8_t exit_code;         /**< The exit status: the guest's (any u8), or 134 for a trap. */
    uint8_t reserved[6];       /**< Zero. */
} isoline_command_outcome_t;

#if defined(__cplusplus)
extern "C"
{
#endif

    /**
     * New grants: arguments, standard streams, clocks and randomness, and nothing else.
     * @param outGrants Receives them, owned by the caller.
     * @return NULL; or INVALID_ARGUMENT for a NULL out pointer.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_grants_new(isoline_wasi_grants_t** outGrants)
        ISOLINE_NOEXCEPT;

    /** Deletes @p grants; NULL is nothing to do. */
    ISOLINE_API void ISOLINE_CALL isoline_wasi_grants_delete(isoline_wasi_grants_t* grants) ISOLINE_NOEXCEPT;

    /**
     * Appends an argument (UTF-8, @p length bytes); the first is the program's name.
     * @return NULL; or INVALID_ARGUMENT for text that is not UTF-8, or a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_grants_add_argument(
        isoline_wasi_grants_t* grants, char const* text, size_t length) ISOLINE_NOEXCEPT;

    /**
     * Appends an environment variable (UTF-8).
     * @return NULL; or INVALID_ARGUMENT for a name that is empty or holds '=', text that is not UTF-8, or a
     * NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_wasi_grants_add_environment(isoline_wasi_grants_t* grants,
                                        char const* name,
                                        size_t nameLength,
                                        char const* value,
                                        size_t valueLength) ISOLINE_NOEXCEPT;

    /**
     * Grants the host directory @p hostPath to the guest as @p guestPath (both UTF-8). It is opened when a
     * store is made: a missing one is refused there (WASI_SETUP). The guest reaches nothing outside it.
     * @return NULL; or INVALID_ARGUMENT for an empty path, text that is not UTF-8, an unknown access, or a
     * NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_wasi_grants_add_directory(isoline_wasi_grants_t* grants,
                                      char const* hostPath,
                                      size_t hostPathLength,
                                      char const* guestPath,
                                      size_t guestPathLength,
                                      isoline_directory_access_t access) ISOLINE_NOEXCEPT;

    /**
     * Sets what the guest's get-initial-cwd answers (UTF-8); none by default.
     * @return NULL; or INVALID_ARGUMENT for text that is not UTF-8, or a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_grants_set_working_directory(
        isoline_wasi_grants_t* grants, char const* guestPath, size_t length) ISOLINE_NOEXCEPT;

    /**
     * New WASI options: the default caps, every standard stream ISOLINE_STDIO_NULL, a pool of two threads.
     * @param outOptions Receives them, owned by the caller.
     * @return NULL; or INVALID_ARGUMENT for a NULL out pointer.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_options_new(isoline_wasi_options_t** outOptions)
        ISOLINE_NOEXCEPT;

    /** Deletes @p options; NULL is nothing to do. */
    ISOLINE_API void ISOLINE_CALL isoline_wasi_options_delete(isoline_wasi_options_t* options)
        ISOLINE_NOEXCEPT;

    /**
     * Sets a cap of the host.
     * @return NULL; UNKNOWN_OPTION for a cap key the library does not know; INVALID_ARGUMENT for a value past
     * the cap's width or below its least (ISOLINE_WASI_LIMIT_BLOCKING_THREADS: 2), or a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_options_set_limit(isoline_wasi_options_t* options,
                                                                             isoline_wasi_limit_t limit,
                                                                             uint64_t value) ISOLINE_NOEXCEPT;

    /**
     * Sets what standard stream @p stream is.
     * @return NULL; or INVALID_ARGUMENT for an unknown stream or mode, or NULL options.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_wasi_options_set_stdio_mode(isoline_wasi_options_t* options,
                                        isoline_stdio_stream_t stream,
                                        isoline_stdio_mode_t mode) ISOLINE_NOEXCEPT;

    /**
     * Sets the callbacks of the standard streams whose mode is ISOLINE_STDIO_CALLBACK, replacing those set
     * before (whose finalizer then runs, unless a host still holds them).
     * @param read Reads standard input; NULL for an input that ends at once.
     * @param write Takes standard output and error; NULL drops them.
     * @param finalizer Called once with @p context when the options and every host made with them are gone;
     * NULL for none. Called also when the callbacks are refused.
     * @return NULL; or INVALID_ARGUMENT for NULL options.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_wasi_options_set_stdio_callbacks(isoline_wasi_options_t* options,
                                             isoline_stdio_read_callback_t read,
                                             isoline_stdio_write_callback_t write,
                                             void* context,
                                             void(ISOLINE_CALL* finalizer)(void*)) ISOLINE_NOEXCEPT;

    /**
     * Runs the host's blocking calls on the embedder's executor instead of a pool of the library's: no thread
     * is made for them. @p submit is called from any thread.
     * @param submit Hands one blocking call to the executor; NULL restores the library's pool.
     * @param finalizer Called once with @p context when the options and every host made with them are gone;
     * NULL for none. Called also when the executor is refused.
     * @return NULL; or INVALID_ARGUMENT for NULL options.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_wasi_options_set_blocking_executor(isoline_wasi_options_t* options,
                                               isoline_blocking_submit_callback_t submit,
                                               void* context,
                                               void(ISOLINE_CALL* finalizer)(void*)) ISOLINE_NOEXCEPT;

    /**
     * Admits @p operation on the addresses and ports @p rule names (UTF-8): `ADDRESS[/PREFIX]:PORT[-PORT]`,
     * the address a dotted IPv4 one, a bracketed IPv6 one or `*`, a port a number or `*`
     * (`10.0.0.0/8:80-443`,
     * `[::1]:8080`, `*:*`). A host with no rule refuses every connect, bind and listen of its guests, and an
     * HTTP request's dial (destination-IP-prohibited).
     * @return NULL; NETWORK_RULE for a rule that does not parse (the message says why); INVALID_ARGUMENT for
     * an unknown operation, or a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_wasi_options_add_network_rule(isoline_wasi_options_t* options,
                                          isoline_network_operation_t operation,
                                          char const* rule,
                                          size_t length) ISOLINE_NOEXCEPT;

    /**
     * Admits name lookups of @p name (UTF-8): a host name (`api.example.com`, IDNA-mapped: `bücher.example`),
     * `*.SUFFIX` for every name beneath one, or `*`. A host with no lookup rule refuses every lookup.
     * @return NULL; NETWORK_RULE for a name that is no host name; INVALID_ARGUMENT for a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_options_add_lookup(isoline_wasi_options_t* options,
                                                                              char const* name,
                                                                              size_t length) ISOLINE_NOEXCEPT;

    /**
     * Sets what outgoing https trusts: the system's store (the default), nothing, or the PEM bundle at @p
     * path (UTF-8), read when the host is made. Verification cannot be turned off. In a build without TLS,
     * every https request fails with configuration-error.
     * @param path The bundle, for ISOLINE_TLS_TRUST_FILE; else ignored.
     * @return NULL; WASI_SETUP for SYSTEM or FILE in a build without TLS; INVALID_ARGUMENT for an unknown
     * trust, FILE without a path, or NULL options.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_wasi_options_set_tls_trust(isoline_wasi_options_t* options,
                                       isoline_tls_trust_t trust,
                                       char const* path,
                                       size_t length) ISOLINE_NOEXCEPT;

    /**
     * Runs @p work, once, and deletes it; on a thread of the embedder's executor. NULL is nothing to do. Work
     * run after its host is gone (isoline_wasi_host_delete() and the host's last store) does nothing but end:
     * the host, as it ends, waits for the work running then and runs the rest itself, on its own thread, as
     * its own pool runs what is queued at its end, so that what waits for the work ends.
     */
    ISOLINE_API void ISOLINE_CALL isoline_blocking_work_run(isoline_blocking_work_t* work) ISOLINE_NOEXCEPT;

    /** Deletes @p work without running it: what waits for it is abandoned. NULL is nothing to do. */
    ISOLINE_API void ISOLINE_CALL isoline_blocking_work_delete(isoline_blocking_work_t* work)
        ISOLINE_NOEXCEPT;

    /**
     * A WASI host of @p options (NULL: the defaults).
     * @param outHost Receives it, owned by the caller; it lives on while a store it serves does.
     * @return NULL; or WASI_SETUP when its loop, pool or native services cannot be made (the message says
     * which), INVALID_ARGUMENT for a NULL out pointer.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_host_new(
        isoline_wasi_options_t const* options, isoline_wasi_host_t** outHost) ISOLINE_NOEXCEPT;

    /**
     * Deletes @p host: the stores it serves keep it until they are gone. NULL is nothing to do.
     *
     * The thread that ends the host (this call, or the deletion of its last store) then waits for the
     * blocking work of the embedder's executor in progress, runs the work that executor has not run yet
     * itself, joins the pool's threads after the calls they run returned, and runs the host's loop dry, so
     * that every call waiting for that work ends. Its end can therefore block for as long as a blocking call
     * takes. The loop runs for at most 5 seconds: a call that has not ended by then is left suspended, and
     * what it holds is leaked rather than freed while it is in use.
     */
    ISOLINE_API void ISOLINE_CALL isoline_wasi_host_delete(isoline_wasi_host_t* host) ISOLINE_NOEXCEPT;

    /**
     * Defines the WASI interfaces the host implements on @p linker: wasi:random, wasi:clocks, wasi:cli,
     * wasi:filesystem and wasi:sockets (which the host's network rules police: by default every operation is
     * refused), and the WASI 0.2.9 interfaces. A guest's wasi:http imports stay unsatisfied.
     * @return NULL; or INVALID_ARGUMENT for a linker that defines one of them already, or a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_host_define(
        isoline_wasi_host_t const* host, isoline_component_linker_t* linker) ISOLINE_NOEXCEPT;

    /**
     * Defines wasi:http's client (wasi:http/types and wasi:http/client) on @p linker: its requests dial
     * through the host's network rules and lookups, over its loop, with its TLS trust.
     * @return NULL; or INVALID_ARGUMENT for a linker that defines one of them already, or a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_host_define_http(
        isoline_wasi_host_t const* host, isoline_component_linker_t* linker) ISOLINE_NOEXCEPT;

    /**
     * Says that standard input may have bytes again: a guest read that waits after
     * ISOLINE_STDIO_READ_WOULD_BLOCK asks the read callback again. Any thread. NULL is nothing to do.
     */
    ISOLINE_API void ISOLINE_CALL isoline_wasi_host_input_ready(isoline_wasi_host_t const* host)
        ISOLINE_NOEXCEPT;

    /**
     * A store of @p engine served by @p host with @p grants: its granted directories are opened (each once),
     * its caps checked. Not from inside a callback of the host's.
     * @param options Its caps and wake callback; NULL is the defaults.
     * @param grants What its guests are granted; NULL is the defaults (isoline_wasi_grants_new()).
     * @param outStore Receives it, owned by the caller.
     * @return NULL; WASI_SETUP for a granted directory that does not open, too many of them, arguments or an
     * environment past their caps (the message names it); REENTRANT_CALL while the host's loop runs;
     * INVALID_ARGUMENT for caps that would refuse every thread the store makes, or a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_component_store_new_wasi(wasm_engine_t* engine,
                                     isoline_component_store_options_t const* options,
                                     isoline_wasi_host_t* host,
                                     isoline_wasi_grants_t const* grants,
                                     isoline_component_store_t** outStore) ISOLINE_NOEXCEPT;

    /**
     * Runs @p host's loop and @p store's in turn until @p call resolved, for at most @p timeoutNanoseconds in
     * all (0: run what is ready, and return), on the calling thread: the host's callbacks (standard streams,
     * blocking work handed back) run in it. It waits while neither loop has work, until one does. A timeout
     * is an outcome, never an error. An interrupt of the store ends the wait within 10 milliseconds: the call
     * fails INTERRUPTED.
     * @param store A store of @p host.
     * @param outOutcome Receives how it ended.
     * @return NULL; REENTRANT_CALL from inside the store or one of the host's callbacks, or while the host's
     * loop runs on another thread; WASI_SETUP for a store of another host or none; FOREIGN_STORE for a call
     * of another store; STORE_DELETED; INVALID_ARGUMENT for a NULL argument; or CALL, holding the trap of a
     * failure that locked the store down.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_host_run_until(isoline_wasi_host_t* host,
                                                                          isoline_component_store_t* store,
                                                                          isoline_call_t const* call,
                                                                          uint64_t timeoutNanoseconds,
                                                                          isoline_run_outcome_t* outOutcome)
        ISOLINE_NOEXCEPT;

    /**
     * Runs the wasi:cli/command @p instance exports (its `wasi:cli/run@0.3.2#run`) to its end on @p host's
     * loop, as isoline_wasi_host_run_until() drives it, for at most @p timeoutNanoseconds.
     * @param store The store of @p instance, which @p host serves.
     * @param outOutcome Receives how it ended; its struct_size set by the caller.
     * @param outTrap Receives the trap of a TRAPPED or HOST_FAILURE end, owned by the caller, else NULL; may
     * be NULL.
     * @return NULL, however the guest ended; NOT_A_COMMAND for an instance that exports no `run`, or one that
     * takes arguments; REENTRANT_CALL from inside the store or one of the host's callbacks, or while another
     * thread drives the host; FOREIGN_STORE for a store of another host or an instance of another store;
     * STORE_DELETED; INVALID_ARGUMENT for a struct_size outside 9 to 4096, or a NULL argument.
     */
    ISOLINE_API isoline_error_t* ISOLINE_CALL
    isoline_wasi_run_command(isoline_wasi_host_t* host,
                             isoline_component_store_t* store,
                             isoline_component_instance_t const* instance,
                             uint64_t timeoutNanoseconds,
                             isoline_command_outcome_t* outOutcome,
                             wasm_trap_t** outTrap) ISOLINE_NOEXCEPT;

#if defined(__cplusplus)
}
#endif
