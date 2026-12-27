/* SPDX-License-Identifier: Apache-2.0 */
/* isoline_interrupt_handle_interrupt() from a signal handler (plan P17a, D6: it is async-signal-safe): a
 * SIGALRM 50 ms into `loop (br 0)` ends the call with ISOLINE_CALL_FAILURE_INTERRUPTED. POSIX only (CMake
 * builds it where there is SIGALRM); a 10 s watchdog ends a call the interrupt never reached. Label
 * threading.
 *
 * Skipped under ThreadSanitizer. Its runtime runs no handler of an asynchronous signal at once, unless the
 * thread is in a blocking call it intercepts: it marks the signal pending, and runs the handler at the
 * thread's next intercepted call or instrumented atomic (compiler-rt's sighandler() and
 * ProcessPendingSignals()). The compiled code of `loop (br 0)`, whose poll is a plain load, makes neither, so
 * the handler never runs. asyncCall.interruptFromSignalEndsRunUntil interrupts from a handler under TSan too,
 * and c_api.threads ends this loop from another thread. */
#define _XOPEN_SOURCE 700

#include <sys/time.h>

#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ThreadShim.h"
#include <isoline/c/isoline.h>

#define C_TEST_SUITE    "signal"
#define C_TEST_CASES(X) X(interruptFromSignal)
#include "IsolineCTest.h"

/* Whether this build's runtime holds a signal back until the thread leaves the guest's code. */
#if defined(__SANITIZE_THREAD__)
    #define C_TEST_DEFERS_SIGNALS 1
#elif defined(__has_feature)
    #if __has_feature(thread_sanitizer)
        #define C_TEST_DEFERS_SIGNALS 1
    #endif
#endif
#ifndef C_TEST_DEFERS_SIGNALS
    #define C_TEST_DEFERS_SIGNALS 0
#endif

/* The exit status CTest reports as a skip (tests/c/CMakeLists.txt). */
#define C_TEST_SKIPPED 77

/* (module (func (export "loop") (loop (br 0)))) */
static uint8_t const c_test_loop[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x04, 0x01, 0x60, 0x00,
    0x00, 0x03, 0x02, 0x01, 0x00, 0x07, 0x08, 0x01, 0x04, 0x6c, 0x6f, 0x6f, 0x70,
    0x00, 0x00, 0x0a, 0x09, 0x01, 0x07, 0x00, 0x03, 0x40, 0x0c, 0x00, 0x0b, 0x0b,
};

/* What the handler interrupts: written before the timer is armed, read only by the handler. */
static isoline_interrupt_handle_t const* volatile c_test_handle = NULL;

static void c_test_on_alarm(int signal)
{
    (void) signal;
    isoline_interrupt_handle_interrupt(c_test_handle);
}

ISOLINE_TEST_CASE(interruptFromSignal)
{
    wasm_engine_t* const engine = wasm_engine_new();
    wasm_store_t* const store = wasm_store_new(engine);
    wasm_module_t* module = NULL;
    wasm_instance_t* instance = NULL;
    wasm_extern_vec_t exports = { 0, NULL };
    wasm_val_vec_t none = { 0, NULL };
    wasm_val_vec_t results = { 0, NULL };
    isoline_interrupt_handle_t* handle = NULL;
    struct sigaction action;
    struct itimerval timer;
    wasm_trap_t* trap = NULL;
    isoline_error_t* const error = isoline_module_new(engine, c_test_loop, sizeof c_test_loop, &module);
    REQUIRE(error == NULL);
    instance = wasm_instance_new(store, module, NULL, NULL);
    REQUIRE(instance != NULL);
    wasm_instance_exports(instance, &exports);
    REQUIRE(exports.size == 1);
    handle = isoline_store_interrupt_handle(store);
    REQUIRE(handle != NULL);
    c_test_handle = handle;
    memset(&action, 0, sizeof action);
    action.sa_handler = &c_test_on_alarm;
    sigemptyset(&action.sa_mask);
    REQUIRE(sigaction(SIGALRM, &action, NULL) == 0);
    memset(&timer, 0, sizeof timer);
    timer.it_value.tv_usec = 50000;
    c_test_watchdog_start(10, "interruptFromSignal: loop (br 0)");
    REQUIRE(setitimer(ITIMER_REAL, &timer, NULL) == 0);
    trap = wasm_func_call(wasm_extern_as_func_const(exports.data[0]), &none, &results);
    c_test_watchdog_stop();
    REQUIRE(trap != NULL);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_INTERRUPTED);
    wasm_trap_delete(trap);
    c_test_handle = NULL;
    isoline_interrupt_handle_delete(handle);
    wasm_extern_vec_delete(&exports);
    wasm_instance_delete(instance);
    wasm_module_delete(module);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}

int main(int argc, char** argv)
{
    if (C_TEST_DEFERS_SIGNALS)
    {
        puts("skipped signal.interruptFromSignal: ThreadSanitizer runs no signal handler while compiled code "
             "loops");
        return C_TEST_SKIPPED;
    }
    return c_test_run_all(argc, argv);
}
