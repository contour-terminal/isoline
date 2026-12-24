// SPDX-License-Identifier: Apache-2.0
//
// The second source of the debug guest `names` (names.cpp).
#include "names.hpp"

namespace split
{

int elsewhere = 6;
int Counted::total = 61;

int useElsewhere()
{
    return elsewhere;
}

} // namespace split

int onlyElsewhere = 62;

/// Nobody but this source can mean it.
static int volatile ownOfOther = 63;

int useOwnOfOther()
{
    return ownOfOther;
}

void keep(void const* address)
{
    ownOfOther = address != nullptr ? ownOfOther : 0;
}
