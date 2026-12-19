/* SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * sightglass-blake3-simd: Sightglass's blake3-simd benchmark (benchmarks/blake3-simd/benchmark.c), adapted to
 * run(iterations) and the shim: BLAKE3's hand-written SSE2 implementation (blake3_sse2.c), its intrinsics
 * lowered to Wasm SIMD by Sightglass's wasm_sse_compat.h, with Sightglass's patch forcing the dispatcher onto
 * it. Sightglass hashes a file it reads through WASI; here the input is 64 KiB generated in memory, and every
 * iteration hashes it with its first four bytes set to the iteration. BLAKE3 is the C implementation at the
 * commit scripts/tools.lock pins (blake3.*), fetched and patched by benchmarks/build-guests.sh.
 */
#include <stdint.h>

#include "benchmark.h"
#include "blake3.h"

/* The input's size: 64 chunks of BLAKE3's 1 KiB, so that hash_many takes them four at a time. */
#define INPUT_BYTES (64U * 1024U)

static uint8_t input[INPUT_BYTES];

BENCHMARK_EXPORT int64_t run(int32_t iterations)
{
    benchmark_reset_arena();
    uint32_t state = 0x243f6a88U;
    for (uint32_t i = 0; i < INPUT_BYTES; i++)
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        input[i] = (uint8_t) state;
    }
    uint64_t checksum = BENCHMARK_CHECKSUM_SEED;
    for (int32_t iteration = 0; iteration < iterations; iteration++)
    {
        memcpy(input, &iteration, sizeof iteration);
        blake3_hasher hasher;
        blake3_hasher_init(&hasher);
        blake3_hasher_update(&hasher, input, INPUT_BYTES);
        uint8_t output[BLAKE3_OUT_LEN];
        blake3_hasher_finalize(&hasher, output, BLAKE3_OUT_LEN);
        checksum = benchmark_mix_bytes(checksum, output, BLAKE3_OUT_LEN);
    }
    return (int64_t) checksum;
}
