// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file
/// What both storages share: the time a clock's now is stored as, and the bounded heap a scan keeps the
/// oldest entries in.

#include <core/fs/Descriptor.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <isoline/cache/CacheStorage.hpp>

namespace isoline::cache::detail
{

/// @param when A wall-clock time.
/// @return It as a file time, the nanoseconds below its second kept.
[[nodiscard]] core::fs::FileTime fileTimeOf(std::chrono::system_clock::time_point when) noexcept;

/// The @c wanted least recently used of the entries offered to it, held in a max-heap of at most that many,
/// so that what it holds is bounded by @c wanted, not by how many are offered. Entries of one age are
/// ordered by key, so the result does not depend on the order they were offered in.
class OldestEntries
{
  public:
    /// @param wanted How many entries to keep.
    explicit OldestEntries(std::uint32_t wanted);

    /// Keeps @p entry where it is among the oldest seen so far, dropping the youngest kept for it.
    /// @param entry An entry.
    void offer(StoredEntry entry);

    /// @return The entries kept, oldest first; empties the heap.
    [[nodiscard]] std::vector<StoredEntry> takeOldestFirst();

  private:
    std::size_t _wanted;            ///< How many entries to keep.
    std::vector<StoredEntry> _heap; ///< The entries kept: a max-heap, the youngest of them on top.
};

} // namespace isoline::cache::detail
