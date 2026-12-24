/* SPDX-License-Identifier: Apache-2.0 */
/* The ABI diff's selftest fixture (tests/c/AbiCheck.cmake): two builds of one library, the second without
 * isoline_fixture_removed(), which c-abi-diff.sh must report. */
#pragma once

#include <stdint.h>

/** A struct whose layout both builds share. */
typedef struct isoline_fixture_t
{
    uint64_t kept; /**< In both. */
} isoline_fixture_t;

/** In both builds. */
__attribute__((visibility("default"))) uint64_t isoline_fixture_kept(isoline_fixture_t const* fixture);

#if !defined(ISOLINE_FIXTURE_REMOVED)
/** In the first build only. */
__attribute__((visibility("default"))) uint64_t isoline_fixture_removed(isoline_fixture_t const* fixture);
#endif
