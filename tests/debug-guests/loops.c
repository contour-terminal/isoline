// SPDX-License-Identifier: Apache-2.0
//
// A debug guest (guests.txt): loops whose lines the optimiser writes several times, so that a line has code in places
// that are reached without each other. The comments `stop:`, `shows:` and `returns:` are read by tests: guests.txt says
// what they mean. Tests call unrolled() and split() too, by their exports, to come through each of the copies.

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
    source = 2; // stop: run
    return 1;
}
