/* SPDX-License-Identifier: Apache-2.0
 *
 * What the guest takes from the platform instead of WASI: a fixed clock and a trap for abort().
 * Each definition here shadows the wasi-libc archive member that would import from
 * wasi_snapshot_preview1; the import section is checked after linking (build-guest.sh).
 */
#include <sys/time.h>
#include <sys/types.h>

#include <stdint.h>
#include <stdlib.h>
#include <time.h>

/* 2026-01-01T00:00:00Z: Date.now(), Math.random()'s seed and performance.now() are deterministic. */
#define GUEST_EPOCH_SECONDS 1767225600LL

int __clock_gettime(clockid_t clock, struct timespec* ts)
{
    (void) clock;
    ts->tv_sec = GUEST_EPOCH_SECONDS;
    ts->tv_nsec = 0;
    return 0;
}

int clock_gettime(clockid_t clock, struct timespec* ts)
{
    return __clock_gettime(clock, ts);
}

int gettimeofday(struct timeval* restrict tv, void* restrict tz)
{
    (void) tz;
    tv->tv_sec = GUEST_EPOCH_SECONDS;
    tv->tv_usec = 0;
    return 0;
}

time_t time(time_t* out)
{
    if (out)
        *out = GUEST_EPOCH_SECONDS;
    return GUEST_EPOCH_SECONDS;
}

_Noreturn void abort(void)
{
    __builtin_trap();
}

/* stdio's sinks. QuickJS writes to stdout/stderr only in debug dumps; the guest's output is
 * env.print. These shadow the musl internals whose archive members import fd_write, fd_seek,
 * fd_close and fd_fdstat_get, and the FILE lock whose futex wait imports clock_time_get, so
 * snprintf and friends stay usable and every stream write is discarded. */
struct _IO_FILE;

size_t __stdio_write(struct _IO_FILE* file, unsigned char const* bytes, size_t length)
{
    (void) file;
    (void) bytes;
    return length;
}

size_t __stdout_write(struct _IO_FILE* file, unsigned char const* bytes, size_t length)
{
    return __stdio_write(file, bytes, length);
}

off_t __stdio_seek(struct _IO_FILE* file, off_t offset, int whence)
{
    (void) file;
    (void) offset;
    (void) whence;
    return -1;
}

int __stdio_close(struct _IO_FILE* file)
{
    (void) file;
    return 0;
}

int __lockfile(struct _IO_FILE* file)
{
    (void) file;
    return 0;
}

void __unlockfile(struct _IO_FILE* file)
{
    (void) file;
}
