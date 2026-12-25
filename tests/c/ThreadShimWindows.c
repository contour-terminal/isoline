/* SPDX-License-Identifier: Apache-2.0 */
/* ThreadShim.h over Windows threads. */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#include "ThreadShim.h"

typedef struct c_test_start_t
{
    c_test_thread_body_t body;
    void* context;
} c_test_start_t;

static DWORD WINAPI c_test_thread_main(LPVOID argument)
{
    c_test_start_t const start = *(c_test_start_t*) argument;
    free(argument);
    start.body(start.context);
    return 0;
}

int c_test_thread_start_with_stack(c_test_thread_t* thread,
                                   c_test_thread_body_t body,
                                   void* context,
                                   size_t stackBytes)
{
    c_test_start_t* const start = malloc(sizeof(c_test_start_t));
    HANDLE handle = NULL;
    if (start == NULL)
        return -1;
    start->body = body;
    start->context = context;
    /* A stack size of 0 is the executable's default; any other is the stack's reservation. */
    handle = CreateThread(NULL,
                          stackBytes,
                          &c_test_thread_main,
                          start,
                          stackBytes == 0 ? 0 : STACK_SIZE_PARAM_IS_A_RESERVATION,
                          NULL);
    if (handle == NULL)
    {
        free(start);
        return -1;
    }
    thread->handle = handle;
    return 0;
}

int c_test_thread_start(c_test_thread_t* thread, c_test_thread_body_t body, void* context)
{
    return c_test_thread_start_with_stack(thread, body, context, 0);
}

void c_test_thread_join(c_test_thread_t* thread)
{
    WaitForSingleObject((HANDLE) thread->handle, INFINITE);
    CloseHandle((HANDLE) thread->handle);
    thread->handle = NULL;
}

void c_test_sleep_ms(uint32_t milliseconds)
{
    Sleep(milliseconds);
}

static HANDLE c_test_watchdog_event = NULL;
static HANDLE c_test_watchdog_thread = NULL;
static uint32_t c_test_watchdog_seconds = 0;
static char const* c_test_watchdog_what = "";

static DWORD WINAPI c_test_watchdog_main(LPVOID argument)
{
    (void) argument;
    if (WaitForSingleObject(c_test_watchdog_event, c_test_watchdog_seconds * 1000U) != WAIT_OBJECT_0)
    {
        fprintf(
            stderr, "watchdog: %s did not end within %u s\n", c_test_watchdog_what, c_test_watchdog_seconds);
        fflush(stderr);
        ExitProcess(3);
    }
    return 0;
}

void c_test_watchdog_start(uint32_t seconds, char const* what)
{
    c_test_watchdog_seconds = seconds;
    c_test_watchdog_what = what;
    c_test_watchdog_event = CreateEventA(NULL, TRUE, FALSE, NULL);
    c_test_watchdog_thread = CreateThread(NULL, 0, &c_test_watchdog_main, NULL, 0, NULL);
}

void c_test_watchdog_stop(void)
{
    SetEvent(c_test_watchdog_event);
    WaitForSingleObject(c_test_watchdog_thread, INFINITE);
    CloseHandle(c_test_watchdog_thread);
    CloseHandle(c_test_watchdog_event);
}

void c_test_counter_increment(long* counter)
{
    InterlockedIncrement((LONG volatile*) counter);
}

long c_test_counter_load(long* counter)
{
    return InterlockedCompareExchange((LONG volatile*) counter, 0, 0);
}
