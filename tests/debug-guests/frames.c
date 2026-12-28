/* SPDX-License-Identifier: Apache-2.0
 *
 * A debug guest (guests.txt): functions whose stack frames clang sets up in other ways than by one subtraction, and
 * one that gives the local with its frame's address to another value where it needs the address no more. The
 * comments `stop:`, `shows:` and `returns:` are read by tests: guests.txt says what they mean.
 */

int volatile sink;

/* What takes a pointer keeps the variable on the stack. */
__attribute__((noinline)) void keep(int* kept)
{
    __asm__ volatile("nop" : : "r"(kept) : "memory");
}

/* A frame that is aligned after it was made. */
__attribute__((noinline)) int aligned(int value)
{
    // shows: wide = { [0] = 5, [1] = 6 }
    _Alignas(64) int wide[2] = { value, value + 1 };
    // shows: narrow = 7
    int narrow = value + 2;
    keep(wide);
    keep(&narrow);
    sink = narrow;           // stop: aligned
    return wide[1] + narrow;
}

/* A frame that grows: its address is a copy of the stack pointer. */
__attribute__((noinline)) int grown(int count)
{
    // shows: fixed = 8
    int fixed = count + 5;
    int* room = __builtin_alloca((unsigned long) count * sizeof(int));
    room[0] = fixed;
    keep(room);
    keep(&fixed);
    sink = fixed;           // stop: grown
    return room[0] + fixed;
}

__attribute__((noinline)) int next(int value)
{
    keep(&value);
    return value + 1;
}

__attribute__((noinline)) _Noreturn void fail(int product, int difference)
{
    sink = product;
    sink = difference;
    __builtin_trap();
}

/* The branch never returns, and needs no variable on the stack. run() does not go there: a test does. */
__attribute__((export_name("checked"), noinline)) int checked(int value)
{
    // shows: buffer = { [0] = 2, [1] = 3 }
    int buffer[2] = { value, value + 1 };
    keep(buffer);
    int first = buffer[0];
    if (first > 3)
    {
        int one = next(first);
        int two = next(one + 1);
        fail(one * two, one - two);
    }
    sink = first;                       // stop: checked
    return next(first + 5) + buffer[1];
}

/// returns: 1
__attribute__((export_name("run"))) int run(void)
{
    if (aligned(5) != 13)
        return -__LINE__;
    if (grown(3) != 16)
        return -__LINE__;
    if (checked(2) != 11)
        return -__LINE__;
    sink = 0;
    return 1;
}
