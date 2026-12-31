// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

// What a list kept in a std::deque holds beyond its records: the deque allocates by blocks, whose size is the
// standard library's choice, and the blocks at its ends are part empty.

namespace isoline::runtime
{

/// The most bytes one block of a std::deque<T> takes, with any of the standard libraries Isoline is built
/// with. libc++'s (22.1) is the largest: 4,096 bytes of records smaller than 256 bytes, or 16 larger ones. A
/// block of libstdc++'s (14.2) is 512 bytes or one record, one of MSVC's library (14.44) 16 bytes or one
/// record. The largest of them on every platform, so that a bound checked with one library holds with the
/// others.
/// @tparam T The record.
/// @return The bytes, with the allocator's header and the block's place in the deque's map, old and new while
/// the map grows.
template <typename T>
[[nodiscard]] consteval uint64_t listBlockBytes() noexcept
{
    constexpr auto SmallRecordsBytes = std::size_t { 4096 };
    constexpr auto LargeRecords = std::size_t { 16 };
    constexpr auto AllocatorHeaderBytes = std::size_t { 16 };
    return std::max(SmallRecordsBytes, LargeRecords * sizeof(T)) + AllocatorHeaderBytes + (3 * sizeof(T*));
}

/// The most bytes that lists of @p Records, appended to and truncated, hold beyond the most records they had
/// at once: less than two blocks each, since libc++ keeps one that a truncation emptied. MSVC's library keeps
/// them all, which its records were counted for.
/// @tparam Records The record of each list.
/// @return The bytes.
template <typename... Records>
[[nodiscard]] consteval uint64_t listSlackBytes() noexcept
{
    return 2 * (listBlockBytes<Records>() + ... + uint64_t { 0 });
}

} // namespace isoline::runtime
