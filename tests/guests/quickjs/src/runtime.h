/* SPDX-License-Identifier: Apache-2.0
 *
 * The part of the QuickJS guests both drivers share (conformance.c, benchmark.c): one script evaluated in
 * a fresh QuickJS runtime, its printed lines hashed and handed to a sink.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

/* What the guest caps QuickJS's own stack at, in bytes. Every JS call is a C recursion of
 * JS_CallInternal on the shadow stack (1 MiB, -z stack-size), and left at QuickJS's default, deep JS
 * recursion runs into an engine's own call-depth or native-stack limit first, which differs from engine
 * to engine (Wasmtime traps where Isoline's engines do not). Capped here, it is a RangeError at the same
 * JS depth on every engine: 07-exceptions.js prints that depth, and its expected output pins it. */
#define GUEST_JS_STACK_BYTES (128 * 1024)

/* Where a printed line goes: its UTF-8 bytes, without the newline. */
typedef void (*guest_sink)(char const* bytes, size_t length);

/* One script to evaluate. */
struct guest_script
{
    char const* name;   /* The file name its errors and stack traces name. */
    char const* source; /* NUL-terminated, as JS_Eval requires. */
    size_t length;      /* Without the NUL. */
};

/* Evaluates script in a fresh runtime with the globals print (each call one line, its arguments joined by
 * spaces) and ITERATIONS (= iterations), drains the job queue (promise reactions, async functions), and
 * prints an uncaught exception and a closing status line.
 * Returns the FNV-1a hash of every line printed, the status line included, as a non-negative i64; or a
 * negative value where QuickJS could not be set up. */
int64_t guest_evaluate(struct guest_script const* script, int32_t iterations, guest_sink sink);
