/* SPDX-License-Identifier: Apache-2.0
 *
 * What the debug guests replace of libc besides benchmarks/shim/cxx-runtime.c, which they are linked with
 * too, so that they import nothing (scripts/build-debug-guests.py). libc++'s string.cpp.o names each function
 * here, for std::to_string(), std::stoi() and the like, which no guest calls; libc's own would bring stdio,
 * and that WASI.
 */
#include <stddef.h>

/* Functions that write a text into a buffer. */
#define UNUSED_PRINTER(name, character)                                    \
    int name(character* buffer, size_t size, character const* format, ...) \
    {                                                                      \
        (void) buffer;                                                     \
        (void) size;                                                       \
        (void) format;                                                     \
        __builtin_trap();                                                  \
    }

/* Functions that read a floating-point number. */
#define UNUSED_FLOAT_READER(name, result, character)    \
    result name(character const* text, character** end) \
    {                                                   \
        (void) text;                                    \
        (void) end;                                     \
        __builtin_trap();                               \
    }

/* Functions that read an integer. */
#define UNUSED_INTEGER_READER(name, result, character)            \
    result name(character const* text, character** end, int base) \
    {                                                             \
        (void) text;                                              \
        (void) end;                                               \
        (void) base;                                              \
        __builtin_trap();                                         \
    }

UNUSED_PRINTER(snprintf, char)
UNUSED_PRINTER(swprintf, wchar_t)
UNUSED_FLOAT_READER(strtof, float, char)
UNUSED_FLOAT_READER(strtod, double, char)
UNUSED_FLOAT_READER(strtold, long double, char)
UNUSED_FLOAT_READER(wcstof, float, wchar_t)
UNUSED_FLOAT_READER(wcstod, double, wchar_t)
UNUSED_FLOAT_READER(wcstold, long double, wchar_t)
UNUSED_INTEGER_READER(strtol, long, char)
UNUSED_INTEGER_READER(strtoul, unsigned long, char)
UNUSED_INTEGER_READER(strtoll, long long, char)
UNUSED_INTEGER_READER(strtoull, unsigned long long, char)
UNUSED_INTEGER_READER(wcstol, long, wchar_t)
UNUSED_INTEGER_READER(wcstoul, unsigned long, wchar_t)
UNUSED_INTEGER_READER(wcstoll, long long, wchar_t)
UNUSED_INTEGER_READER(wcstoull, unsigned long long, wchar_t)
