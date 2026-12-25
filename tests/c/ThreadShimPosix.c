/* SPDX-License-Identifier: Apache-2.0 */
/* ThreadShim.h over POSIX threads. */
#define _POSIX_C_SOURCE 200809L

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include "ThreadShim.h"

typedef struct c_test_start_t
{
    c_test_thread_body_t body;
    void* context;
} c_test_start_t;

static void* c_test_thread_main(void* argument)
{
    c_test_start_t const start = *(c_test_start_t*) argument;
    free(argument);
    start.body(start.context);
    return NULL;
}

/* Starts @p thread with @p attributes, NULL for the defaults. */
static int c_test_thread_start_with(c_test_thread_t* thread,
                                    c_test_thread_body_t body,
                                    void* context,
                                    pthread_attr_t const* attributes)
{
    pthread_t* const handle = malloc(sizeof(pthread_t));
    c_test_start_t* const start = malloc(sizeof(c_test_start_t));
    if (handle == NULL || start == NULL)
    {
        free(handle);
        free(start);
        return -1;
    }
    start->body = body;
    start->context = context;
    if (pthread_create(handle, attributes, &c_test_thread_main, start) != 0)
    {
        free(handle);
        free(start);
        return -1;
    }
    thread->handle = handle;
    return 0;
}

int c_test_thread_start(c_test_thread_t* thread, c_test_thread_body_t body, void* context)
{
    return c_test_thread_start_with(thread, body, context, NULL);
}

int c_test_thread_start_with_stack(c_test_thread_t* thread,
                                   c_test_thread_body_t body,
                                   void* context,
                                   size_t stackBytes)
{
    pthread_attr_t attributes;
    int result = -1;
    if (pthread_attr_init(&attributes) != 0)
        return -1;
    if (pthread_attr_setstacksize(&attributes, stackBytes) == 0)
        result = c_test_thread_start_with(thread, body, context, &attributes);
    pthread_attr_destroy(&attributes);
    return result;
}

void c_test_thread_join(c_test_thread_t* thread)
{
    pthread_join(*(pthread_t*) thread->handle, NULL);
    free(thread->handle);
    thread->handle = NULL;
}

void c_test_sleep_ms(uint32_t milliseconds)
{
    struct timespec duration;
    duration.tv_sec = (time_t) (milliseconds / 1000U);
    duration.tv_nsec = (long) (milliseconds % 1000U) * 1000000L;
    while (nanosleep(&duration, &duration) != 0)
    {
    }
}

static pthread_mutex_t c_test_watchdog_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t c_test_watchdog_condition = PTHREAD_COND_INITIALIZER;
static int c_test_watchdog_armed = 0;
static uint32_t c_test_watchdog_seconds = 0;
static char const* c_test_watchdog_what = "";
static pthread_t c_test_watchdog_thread;

static void* c_test_watchdog_main(void* argument)
{
    struct timespec deadline;
    (void) argument;
    clock_gettime(CLOCK_REALTIME, &deadline);
    pthread_mutex_lock(&c_test_watchdog_mutex);
    deadline.tv_sec += (time_t) c_test_watchdog_seconds;
    while (c_test_watchdog_armed)
    {
        if (pthread_cond_timedwait(&c_test_watchdog_condition, &c_test_watchdog_mutex, &deadline) != 0
            && c_test_watchdog_armed)
        {
            fprintf(stderr,
                    "watchdog: %s did not end within %u s\n",
                    c_test_watchdog_what,
                    c_test_watchdog_seconds);
            fflush(stderr);
            _exit(3);
        }
    }
    pthread_mutex_unlock(&c_test_watchdog_mutex);
    return NULL;
}

void c_test_watchdog_start(uint32_t seconds, char const* what)
{
    pthread_mutex_lock(&c_test_watchdog_mutex);
    c_test_watchdog_armed = 1;
    c_test_watchdog_seconds = seconds;
    c_test_watchdog_what = what;
    pthread_mutex_unlock(&c_test_watchdog_mutex);
    pthread_create(&c_test_watchdog_thread, NULL, &c_test_watchdog_main, NULL);
}

void c_test_watchdog_stop(void)
{
    pthread_mutex_lock(&c_test_watchdog_mutex);
    c_test_watchdog_armed = 0;
    pthread_cond_signal(&c_test_watchdog_condition);
    pthread_mutex_unlock(&c_test_watchdog_mutex);
    pthread_join(c_test_watchdog_thread, NULL);
}

void c_test_counter_increment(long* counter)
{
    __atomic_fetch_add(counter, 1, __ATOMIC_SEQ_CST);
}

long c_test_counter_load(long* counter)
{
    return __atomic_load_n(counter, __ATOMIC_SEQ_CST);
}
