// SPDX-License-Identifier: Apache-2.0
//
// What both sources of the debug guest `linked` share (guests.txt): each has the template's instance and the
// inline function, and the linker keeps one copy of the code. Both units describe it, with the same
// addresses.
#pragma once

/// A global that one source defines and both use.
extern int linkedCalls;

/// The same instance in both sources.
template <typename T>
T larger(T left, T right)
{
    // shows: left = 4
    // shows: right = 9
    // shows: result = 9
    T const result = left < right ? right : left;
    return result; // stop: shared-template
}

/// An inline function with a static of its own, of which there is one.
inline int countCall(int step)
{
    // shows: step = 1
    // shows: count = 101
    static int count = 100;
    count += step;
    return count; // stop: shared-inline
}

/// Defined in linked-other.cpp.
int otherSource(int value);
