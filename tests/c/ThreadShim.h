/* SPDX-License-Identifier: Apache-2.0 */
/* Threads for the C API's threading tests (threads_test.c, signal_test.c): C11's <threads.h> is missing from
 * macOS and from MSVC's older runtimes, so CMake links one of ThreadShimPosix.c and ThreadShimWindows.c. Each
 * also has a watchdog: a test that waits on another thread ends the process with a message after a deadline,
 * rather than hanging CTest until its timeout. */
#ifndef ISOLINE_TESTS_C_THREAD_SHIM_H
#define ISOLINE_TESTS_C_THREAD_SHIM_H

#include <stddef.h>
#include <stdint.h>

/** A thread's body. */
typedef void (*c_test_thread_body_t)(void* context);

/** A thread started by c_test_thread_start(), joined by c_test_thread_join(). */
typedef struct c_test_thread_t
{
    void* handle;
} c_test_thread_t;

/** Starts a thread running @p body with @p context; returns 0 on success. */
int c_test_thread_start(c_test_thread_t* thread, c_test_thread_body_t body, void* context);

/** Starts a thread running @p body with @p context on a stack of @p stackBytes; returns 0 on success. */
int c_test_thread_start_with_stack(c_test_thread_t* thread,
                                   c_test_thread_body_t body,
                                   void* context,
                                   size_t stackBytes);

/** Waits for @p thread to end. */
void c_test_thread_join(c_test_thread_t* thread);

/** Sleeps for @p milliseconds. */
void c_test_sleep_ms(uint32_t milliseconds);

/** Adds one to @p counter, which other threads count and read through these two at the same time. */
void c_test_counter_increment(long* counter);

/** What @p counter holds, read as c_test_counter_increment() writes it. */
long c_test_counter_load(long* counter);

/** Ends the process with exit status 3 and @p what on stderr unless c_test_watchdog_stop() is called within
 * @p seconds. One watchdog at a time. */
void c_test_watchdog_start(uint32_t seconds, char const* what);

/** Disarms the watchdog. */
void c_test_watchdog_stop(void);

#endif
