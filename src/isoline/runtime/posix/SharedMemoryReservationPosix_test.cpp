// SPDX-License-Identifier: Apache-2.0
//
// The system shared memory allocator's reading of the host's address-space limit (RLIMIT_AS), on POSIX
// systems: CMake adds this file to the unit tests there (src/isoline/CMakeLists.txt), so no source tests for
// the platform. The case is hidden: it needs a limit, which the CTest isoline_test.address_space_limit sets
// with prlimit on the lanes that can run under one.
#include <catch2/catch_test_macros.hpp>

#include <sys/resource.h>

#include <cstdint>

#include <isoline/runtime/LinearMemory.hpp>

TEST_CASE("SharedLinearMemory.reservableBytesReadTheAddressSpaceLimit", "[.][address-space-limit]")
{
    // Under a limit, the system allocator reports it: what is reservable is what the host lets the process
    // map, not the whole range a pointer addresses.
    auto limit = rlimit {};
    REQUIRE(getrlimit(RLIMIT_AS, &limit) == 0);
    REQUIRE(limit.rlim_cur != RLIM_INFINITY);
    CHECK(isoline::runtime::reservedSharedMemoryAllocator().reservableBytes()
          == static_cast<uint64_t>(limit.rlim_cur));
}
