/* SPDX-License-Identifier: Apache-2.0
 *
 * What the C++ guests' runtime takes from libc (benchmarks/build-guests.sh): libc++abi and libunwind, the
 * exnref builds wasi-sdk ships, for the exception guests, and intgemm for sightglass-intgemm-simd, each
 * linked without WASI, so that a guest still imports nothing. Each function here replaces a libc.a member
 * that would import from WASI; libc.a provides the rest (dlmalloc, strcmp), which import nothing.
 *
 * The allocator is libc.a's rather than the shim's arena (benchmark.c, which this replaces for a C++ guest):
 * every throw allocates its exception and frees it when caught, and intgemm's AlignedVector frees too, so an
 * arena that never frees would fill.
 *
 * What is replaced is only reached on a path a guest never takes: abort() traps, as the shim's
 * benchmark_trap() does; libc++abi's messages before it (abort_message(), stderr) are dropped; there is no
 * environment; and there is one thread, so a mutex is always free.
 */
#include <stdarg.h>
#include <stddef.h>

/* Opaque here: nothing is written through them. */
typedef struct FILE FILE;
typedef struct pthread_mutex_t pthread_mutex_t;

FILE* const stderr = NULL;

_Noreturn void abort(void)
{
    __builtin_trap();
}

int fprintf(FILE* stream, char const* format, ...)
{
    (void) stream;
    (void) format;
    return 0;
}

int vfprintf(FILE* stream, char const* format, va_list arguments)
{
    (void) stream;
    (void) format;
    (void) arguments;
    return 0;
}

size_t fwrite(void const* data, size_t size, size_t count, FILE* stream)
{
    (void) data;
    (void) size;
    (void) stream;
    return count;
}

int fputc(int c, FILE* stream)
{
    (void) stream;
    return c;
}

int fflush(FILE* stream)
{
    (void) stream;
    return 0;
}

char* getenv(char const* name)
{
    (void) name;
    return NULL;
}

int pthread_mutex_lock(pthread_mutex_t* mutex)
{
    (void) mutex;
    return 0;
}

int pthread_mutex_unlock(pthread_mutex_t* mutex)
{
    (void) mutex;
    return 0;
}
