// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <vector>

// How much an interpreter's lists may keep room for beyond what they hold, while their invocation is away
// from its code: what the engines' heap bounds (interpreter::heapBytesBound(), reference::heapBytesBound())
// count.

namespace isoline::runtime
{

/// The elements a list may keep room for beyond twice those it holds (dropSpareCapacity()).
inline constexpr auto SpareListCapacity = uint64_t { 16 };

/// Gives back what @p list keeps room for beyond its elements, where that is more than they take and
/// SpareListCapacity. So it has room for at most twice its elements and SpareListCapacity afterwards, and a
/// list whose size goes up and down by less than half keeps its storage.
/// @param list The list; its elements stay, elsewhere where storage was given back.
template <typename T>
constexpr void dropSpareCapacity(std::vector<T>& list)
{
    if (list.capacity() > (2 * list.size()) + SpareListCapacity) [[unlikely]]
        list.shrink_to_fit();
}

} // namespace isoline::runtime
