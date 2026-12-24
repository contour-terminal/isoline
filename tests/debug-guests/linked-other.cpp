// SPDX-License-Identifier: Apache-2.0
//
// The second source of the debug guest `linked` (linked.cpp).
#include "linked.hpp"

namespace
{

/// Another function than linked.cpp's of this name.
int sameName(int value)
{
    // shows: value = 5
    // shows: local = 10
    int const local = value * 2;
    return local; // stop: same-name-other
}

} // namespace

/// Nobody calls it: the linker drops its code, and its debug information stays.
int dropped(int value)
{
    int const never = value * 2;
    return never;
}

int otherSource(int value)
{
    // shows: value = 5
    // shows: most = 10
    int const most = larger(sameName(value), linkedCalls);
    return most + countCall(1); // stop: other-source
}
