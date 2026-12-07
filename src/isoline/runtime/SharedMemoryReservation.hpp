// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>

namespace isoline::runtime
{

/// What ReservedSharedMemoryAllocator::reservableBytes() reports under a host's address-space limit
/// (RLIMIT_AS, the available virtual memory): the limit, capped by what a pointer addresses; that whole range
/// without one. The decision of SharedMemoryReservationPosix.cpp and SharedMemoryReservationWindows.cpp, kept
/// apart from their system calls so that a test can give it a limit the test host does not have.
/// @param addressSpaceLimit The host's limit in bytes, if it sets one.
/// @return The reservable bytes.
[[nodiscard]] constexpr uint64_t reservableBytesUnder(std::optional<uint64_t> addressSpaceLimit) noexcept
{
    auto const addressSpace = uint64_t { std::numeric_limits<uintptr_t>::max() };
    return std::min(addressSpaceLimit.value_or(addressSpace), addressSpace);
}

} // namespace isoline::runtime
