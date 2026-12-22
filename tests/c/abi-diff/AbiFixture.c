/* SPDX-License-Identifier: Apache-2.0 */
#include "AbiFixture.h"

uint64_t isoline_fixture_kept(isoline_fixture_t const* fixture)
{
    return fixture->kept;
}

#if !defined(ISOLINE_FIXTURE_REMOVED)
uint64_t isoline_fixture_removed(isoline_fixture_t const* fixture)
{
    return fixture->kept + 1;
}
#endif
