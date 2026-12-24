// SPDX-License-Identifier: Apache-2.0
//
// A debug guest (guests.txt): what stepping by a line has to get right. Inlined calls beside each other, one
// of them in a block, in a loop, and as the only thing on their lines; and calls whose return leads the
// optimiser's code into another line. Tests step through it, LiveSteps_test.cpp says what a person sees.

namespace
{

int volatile source = 4;
int volatile sink = 0;

[[gnu::always_inline]] inline int first(int value)
{
    sink = value; // runs: first
    return value + 1;
}

[[gnu::always_inline]] inline int second(int value)
{
    sink = value * 2;
    return value + 2;
}

[[gnu::always_inline]] inline void put(int value)
{
    sink = value;
}

/// The call of `second` is in a block, and that of `first` in front of the block.
[[gnu::noinline]] int inABlock(int value)
{
    int result = first(value);
    if (result > 0)
    {
        int const more = second(result);
        result += more;
    }
    return result;
}

/// Lines that are nothing but an inlined call: the optimiser marks the first alone as a statement.
[[gnu::noinline]] int inARow(int value)
{
    put(1);
    put(2);
    put(value);
    return value;
}

[[gnu::noinline]] int inALoop(int count)
{
    for (int index = 0; index < count; ++index)
        put(source);
    return count;
}

[[gnu::noinline]] void nothing()
{
    sink = 0;
}

/// Behind the calls the optimiser has code of the loop.
[[gnu::noinline]] int behindCalls(int count)
{
    nothing();
    do
    {
        sink = count;
        --count;
    } while (count > source);
    nothing();
    return count;
}

/// What the optimiser sets with one instruction for two members, but for the last one.
struct Filled
{
    int left = 2;
    int right = 3;
    int count = 3;
    int whole = 9;
    int part = 1;

    Filled() {}
};

/// Keeps what an address leads to: anyone may read it from here on.
[[gnu::noinline]] void keep(void const* address)
{
    __asm__ volatile("nop" : : "r"(address) : "memory");
    sink = 0;
}

/// The optimiser needs the 1 of `part` behind the call again, and gives it that member's line there: a piece
/// of the inlined constructor, which has long run.
[[gnu::noinline]] int behindAPiece()
{
    Filled const filled;
    keep(&filled);
    int volatile one = 1;
    return one + filled.part;
}

[[gnu::noinline]] void mark(int value)
{
    sink = value + 1;
}

[[gnu::noinline]] void note(int value)
{
    sink = value;
}

/// Two lines that a loop inlines in each of its turns, and a call at the end, behind which `obtain` begins.
[[gnu::always_inline]] inline void link(int value)
{
    source = value;
    mark(value); // runs: link
}

/// It ends in a call, behind which the next turn of `link` begins. Who steps out of `note` expects to come back
/// to this line, in this turn or the next one, but never behind the loop while it turns.
[[gnu::always_inline]] inline void obtain(int value)
{
    note(value * 2);
}

/// The optimiser unrolls the loop, and has one copy of `link` for all of its turns.
[[gnu::noinline]] int unrolled(int count)
{
#pragma clang loop unroll(full)
    for (int turn = 0; turn < 3; ++turn)
    {
        link(count + turn);
        obtain(turn);
    }
    return count;
}

} // namespace

/// returns: 1
extern "C" __attribute__((export_name("run"))) int run()
{
    if (inABlock(source) != 12)
        return -1;
    if (inARow(3) != 3)
        return -2;
    if (inALoop(2) != 2)
        return -3;
    if (behindCalls(6) != 4)
        return -4;
    if (behindAPiece() != 2)
        return -5;
    if (unrolled(7) != 7)
        return -6;
    sink = 1; // stop: run
    return 1;
}
