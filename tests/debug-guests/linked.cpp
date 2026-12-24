// SPDX-License-Identifier: Apache-2.0
//
// A debug guest (guests.txt) of two sources, this and linked-other.cpp, so two units, which share linked.hpp.
// The comments `stop:`, `shows:` and `returns:` are read by tests: guests.txt says what they mean.
#include "linked.hpp"

// shows: linkedCalls = 7
int linkedCalls = 7;

namespace
{

/// Its name is in both sources, and so is the name of its variable.
int sameName(int value)
{
    // shows: value = 3
    // shows: local = 4
    int const local = value + 1;
    return local; // stop: same-name
}

} // namespace

/// returns: 226
extern "C" __attribute__((export_name("run"))) int run()
{
    // shows: here = 9
    int const here = larger(4, 9);
    // shows: there = 111
    int const there = otherSource(5);
    // shows: counted = 102
    int const counted = countCall(1);
    // shows: total = 226
    int const total = here + there + counted + sameName(3);
    return total; // stop: run
}
