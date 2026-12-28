// SPDX-License-Identifier: Apache-2.0
//
// A debug guest (guests.txt): optimised code. Templates and calls inlined in each other, a loop, a variable
// that is split in pieces, and variables that were optimised out. The comments `stop:`, `shows:` and
// `returns:` are read by tests: guests.txt says what they mean.
//
// What the optimiser must not know comes from `source`, and what it must not drop goes to `sink`; both are
// volatile.
#include <cstdint>

namespace
{

// shows: source = 5
int volatile source = 5;
int volatile sink = 0;

/// A pair that the optimiser keeps in two Wasm locals.
struct Pair
{
    int first;
    int second;
};

[[gnu::always_inline]] inline int innermost(int value)
{
    // shows at innermost: value = 105
    // shows at innermost: tripled = not available
    int const tripled = value * 3;
    sink = tripled; // stop: innermost
    return tripled + 1;
}

[[gnu::always_inline]] inline int middle(int value)
{
    // shows at innermost: value = 5
    // shows at innermost: shifted = 105
    // shows at innermost: inner = not available
    // shows at middle: inner = 316
    int const shifted = value + 100;
    int const inner = innermost(shifted); // calls: innermost
    sink = inner;                         // stop: middle
    return inner;
}

/// Two instances, for int and for long long, each inlined where it is called.
template <typename T>
[[gnu::always_inline]] inline T scaled(T value)
{
    // shows at scaled: value = 2
    // shows at scaled: result = 10
    T const result = value * static_cast<T>(source);
    sink = static_cast<int>(result); // stop: scaled
    return result;
}

} // namespace

/// Three logical frames at `innermost`: innermost in middle in outer.
[[gnu::noinline]] int outer(int argument)
{
    // shows: argument = 5
    // shows: first = not available
    int const first = middle(argument); // calls: middle
    sink = first;                       // stop: outer
    return first + argument;
}

/// A loop whose body calls an inlined function: `innermost` is inlined here too, one level deep. It stays a
/// loop, so that there is one copy of its body.
[[gnu::noinline]] int looped(int count)
{
    // shows: count = not available
    // shows: sum = not available
    int sum = 0;
#pragma clang loop unroll(disable)
    for (int index = 0; index < count; ++index)
    {
        sum += innermost(index); // calls: innermost
        sink = sum;              // stop: looped
    }
    return sum;
}

/// `pair` lies in pieces: each member has a place of its own, and at the first stop one has none yet.
///
/// At the second stop clang's debug information still names the Wasm locals of `left` and `right`, though
/// `pair` has overwritten both, with 6 and 10: they are not available.
[[gnu::noinline]] int pieces(int left, int right)
{
    // shows at pieces: left = 1
    // shows at pieces: right = 2
    // shows at pieces: pair = { first = 6, second = not available }
    // shows at pieces-changed: left = not available
    // shows at pieces-changed: right = not available
    // shows at pieces-changed: pair = { first = 16, second = 10 }
    Pair pair { left + source, right * source };
    sink = pair.first; // stop: pieces
    pair.first += pair.second;
    sink = pair.first; // stop: pieces-changed
    return pair.first ^ pair.second;
}

/// `half` lies in pieces too. Its second member is never used: its place is an expression that computes it.
[[gnu::noinline]] int partial(int left)
{
    // shows: left = 3
    // shows: unused = 21
    // shows: half = { first = 8, second = 21 }
    int const unused = left * 7;
    Pair half { left + source, unused };
    sink = half.first; // stop: partial
    return half.first;
}

[[gnu::noinline]] long long templates(int value)
{
    // shows: value = 2
    // shows: wide = not available
    // shows at scaled: narrow = not available
    int const narrow = scaled(value);
    long long const wide = scaled(static_cast<long long>(value) << 32);
    return wide + narrow; // stop: templates
}

/// A line with two calls of one inlined function: two copies, both with this line as their caller's.
[[gnu::noinline]] int twoCalls(int value)
{
    // shows: value = 2
    int const both = innermost(value) + innermost(value + 10); // calls: innermost
    sink = both;                                               // stop: two-calls
    return both;
}

/// `fixed` has no place: the debug information holds its value.
[[gnu::noinline]] int constant(int value)
{
    // shows: value = 4
    // shows: fixed = 12
    int const fixed = 12;
    sink = value * fixed; // stop: constant
    return sink + fixed;
}

/// Nobody calls it: the linker drops its code, its ranges and its locations, and their entries stay.
[[gnu::noinline]] int dropped(int value)
{
    int const never = middle(value) + innermost(value);
    sink = never;
    return never * source;
}

/// returns: 1
extern "C" __attribute__((export_name("run"))) int run()
{
    if (outer(source) != 321)
        return -1;
    if (looped(3) != 12)
        return -2;
    if (pieces(1, 2) != 26)
        return -3;
    if (partial(3) != 8)
        return -4;
    if (templates(2) != (10LL << 32) + 10)
        return -5;
    if (twoCalls(2) != 44)
        return -6;
    if (constant(4) != 60)
        return -7;
    sink = 1; // stop: run
    return 1;
}
