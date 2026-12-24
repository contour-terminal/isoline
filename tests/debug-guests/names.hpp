// SPDX-License-Identifier: Apache-2.0
//
// What both sources of the debug guest `names` share (guests.txt).
#pragma once

namespace split
{

/// Defined in names-other.cpp, where nothing of this name is outside of a namespace.
extern int elsewhere;

/// Stands before every function of names.cpp, as what a header has does.
inline int inHeader = 71;

/// Its static is defined in names-other.cpp.
struct Counted
{
    static int total;
};

} // namespace split

/// Defined in names-other.cpp alone, and no namespace has another.
extern int onlyElsewhere;

/// Reads a variable that only names-other.cpp can name.
int useOwnOfOther();

/// Keeps what an address leads to: the optimiser cannot see that nothing happens to it.
void keep(void const* address);
