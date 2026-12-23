// SPDX-License-Identifier: Apache-2.0
//
// A debug guest (guests.txt): loops whose lines the optimiser writes several times, so that a line has code in places
// that are reached without each other. The comments `stop:`, `shows:` and `returns:` are read by tests: guests.txt says
// what they mean. Tests call the loops too, by their exports, and compare how often each line runs with how often a
// breakpoint on it stops.

/// What the loops work on; the optimiser must not know it.
int volatile source = 1;
int table[16];

/// Its loop is unrolled: one copy for several turns together, and one for those that are left over. Its line runs
/// `count` times.
__attribute__((noinline, export_name("unrolled"))) int unrolled(int count, int const* values)
{
    int sum = 0;
    for (int index = 0; index < count; ++index)
        sum ^= values[index] * 5; // stop: unrolled
    return sum;
}

/// Its loop is split by `choice`, which does not change in it: a loop for each case, unrolled each. Its last line runs
/// `count` times in either.
__attribute__((noinline, export_name("split"))) int split(int count, int choice, int* values)
{
    int sum = 0;
    for (int index = 0; index < count; ++index)
    {
        if (choice)
            sum += values[index];
        else
            sum ^= values[index] * 7;
        values[index] = sum * 3; // stop: split
    }
    return sum;
}

/// A `while` whose line begins with the loop itself: it runs once more than the loop turns.
__attribute__((noinline, export_name("collatz"))) int collatz(int number)
{
    int turns = 0;
    while (number != 1) // stop: while
    {
        if (number % 2 != 0)
            number = 3 * number + 1;
        else
            number /= 2;
        ++turns;
    }
    return turns;
}

/// A loop in a loop, the inner one with two conditions.
__attribute__((noinline, export_name("sorted"))) int sorted(int count, int* values)
{
    for (int index = 1; index < count; ++index)
    {
        int const value = values[index];
        int hole = index;
        while (hole > 0 && values[hole - 1] < value)
        {
            values[hole] = values[hole - 1];
            --hole;
        }
        values[hole] = value;
    }
    return values[0];
}

/// A loop whose first turn is unlike the others, so that the optimiser may write it before the loop.
__attribute__((noinline, export_name("peeled"))) int peeled(int count, int* values)
{
    int sum = 0;
    for (int index = 0; index < count; ++index) // runs: peeled
    {
        if (index == 0)
            sum = values[index] * 5;
        else
            sum ^= values[index];
        values[index] = sum * 3 + index;
    }
    return sum;
}

/// Loops that are left and begun again in other places than their ends.
__attribute__((noinline, export_name("leaving"))) int leaving(int count, int const* values)
{
    int sum = 0;
    int index = 0;
    do
    {
        for (int other = 0; other < count; ++other)
        {
            if (values[other] % 3 == 0)
                continue;
            if (values[other] > 12)
                break;
            switch (values[other] % 4)
            {
                case 0: sum += 2; break;
                case 1: sum ^= other; __attribute__((fallthrough));
                case 2: sum += index; break;
                default: --sum;
            }
        }
        ++index;
    } while (index < 3);
    return sum;
}

/// Inlined wherever it is called. Its one line begins a statement in the first of neighbouring copies alone, as
/// clang sees no change of the line in the others.
__attribute__((always_inline)) static inline void put(int value)
{
    source += value; // stop: put
}

/// Copies of an inlined function, one behind the other and in a loop.
__attribute__((noinline, export_name("copied"))) int copied(int count)
{
    put(0); put(0); put(0);
    for (int index = 0; index < count; ++index) // runs: copies
    {
        put(index);
        put(-index);
    }
    if (count > 3)
        put(1);
    else
        put(2);
    put(count > 3 ? -1 : -2);
    return source;
}

/// Twice a number, by a call.
__attribute__((noinline)) int doubled(int value)
{
    return value * 2;
}

/// Lines that are left and come back to within one run of them, which is no copy: two statements over several lines,
/// and a loop whose branch back belongs to its body. A test knows how often the lines marked `runs:` run.
__attribute__((noinline, export_name("parted"))) int parted(int count)
{
    int const larger = count > 4 // runs: ternary
                       ? doubled(count)
                       : doubled(4);
    int const size = count < 3 ? 1 : // runs: chain
                     count < 6 ? 2 :
                                 3;
    int turns = 0;
    do
        ++turns; // runs: turning
    while (turns < count);
    return larger + size + turns;
}

/// Two statements of a macro.
#define ADD_ALL(first, second)    \
    do                            \
    {                             \
        source = (first);         \
        source = source + (second); \
    } while (0)

/// More lines that are come back to within one run, and there repeat one instruction of what they did: a store, or a
/// comparison.
__attribute__((noinline, export_name("listed"))) int listed(int count)
{
    int const before = source;
    ADD_ALL(count, // runs: macro
            doubled(count));
    int result = source;
    source = before;
    if (count > 2 &&
        doubled(count) > 3 && // runs: middle
        count != 50)
        ++result;
    int const numbers[4] = { doubled(1),             // runs: list
                             doubled(2), doubled(3), // runs: list
                             4 };
    return result + numbers[count & 3];
}

/// Gives the table its first values, and says where it is.
__attribute__((noinline, export_name("reset"))) int* reset(void)
{
    for (int index = 0; index < 16; ++index)
        table[index] = index + source;
    return table;
}

/// returns: 1
__attribute__((export_name("run"))) int run(void)
{
    if (unrolled(3, reset()) != (5 ^ 10 ^ 15))
        return -__LINE__;
    if (unrolled(9, reset()) != 53)
        return -__LINE__;
    if (split(4, 1, reset()) != 10)
        return -__LINE__;
    if (split(2, 0, reset()) != (7 ^ 14))
        return -__LINE__;
    if (collatz(6) != 8)
        return -__LINE__;
    if (sorted(9, reset()) != 9)
        return -__LINE__;
    if (peeled(3, reset()) != (5 ^ 2 ^ 3))
        return -__LINE__;
    if (leaving(0, reset()) != 0)
        return -__LINE__;
    if (copied(2) != 1)
        return -__LINE__;
    if (parted(2) != 11)
        return -__LINE__;
    if (listed(2) != 12)
        return -__LINE__;
    source = 2; // stop: run
    return 1;
}
