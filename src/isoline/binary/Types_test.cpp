// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>

#include <isoline/binary/Types.hpp>

using isoline::binary::MemoryType;
using isoline::binary::Sharing;

TEST_CASE("Types.memoryDefaultsToUnshared")
{
    // A memory is unshared unless threads declares it shared, and zero is the unshared case, so a
    // zero-initialized type means what every memory before threads meant.
    CHECK(MemoryType {}.sharing == Sharing::Unshared);
    CHECK(MemoryType { .limits = { .min = 1, .max = 2 } }.sharing == Sharing::Unshared);
    STATIC_CHECK(static_cast<uint8_t>(Sharing::Unshared) == 0);
    STATIC_CHECK(MemoryType {}.sharing == Sharing::Unshared);
}
