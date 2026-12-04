// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/MemoryLayoutTable.hpp>

#include <bit>
#include <cstdint>
#include <limits>
#include <utility>

#include <isoline/meta/Check.hpp>

namespace isoline::runtime
{

MemoryLayout layoutOf(LayoutRow row, uint64_t maxMemoryBytes, uint64_t pageSize) noexcept
{
    ISOLINE_PRECONDITION(std::to_underlying(row) < MemoryLayoutTable.size());
    ISOLINE_PRECONDITION(std::has_single_bit(pageSize));
    ISOLINE_PRECONDITION(maxMemoryBytes
                         <= std::numeric_limits<uint64_t>::max() - MaximumGuardBytes - pageSize);
    auto const& published = MemoryLayoutTable[std::to_underlying(row)];
    // Rounded up to whole pages: the precondition keeps the sum, and the guard after it, a u64.
    auto const cap = (maxMemoryBytes + pageSize - 1) & ~(pageSize - 1);
    return MemoryLayout {
        .reservationBytes =
            published.reservation == ReservationSize::MemoryCap ? cap : published.reservationBytes,
        .guardBytes = published.guardBytes,
    };
}

} // namespace isoline::runtime
