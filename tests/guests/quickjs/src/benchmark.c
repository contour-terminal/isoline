/* SPDX-License-Identifier: Apache-2.0
 *
 * A QuickJS benchmark guest (benchmarks/guests/js-*.wasm): the contract of every benchmark guest
 * (benchmarks/shim/benchmark.h), a core module that imports nothing and exports
 *   run(i32 iterations) -> i64   evaluates the one embedded script with ITERATIONS = iterations in a fresh
 *                                runtime and returns the hash of every line it printed (runtime.h)
 *   memory
 * run(0) does everything but the benchmark's iterations: QuickJS's runtime and context, the parse, the
 * benchmark's setup. What a line prints is hashed and dropped, so that the checksum covers the output.
 */
#include <stdint.h>

#include "runtime.h"

extern struct guest_script const guest_scripts[];

static void discard(char const* bytes, size_t length)
{
    (void) bytes;
    (void) length;
}

__attribute__((export_name("run"))) int64_t run(int32_t iterations)
{
    return guest_evaluate(&guest_scripts[0], iterations, discard);
}
