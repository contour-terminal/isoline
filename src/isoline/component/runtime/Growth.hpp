// SPDX-License-Identifier: Apache-2.0
#pragma once
// How the async runtime's tables grow (P12 Task 4b): a guest decides how many tasks, threads and waitables a
// store holds, so a table makes room ahead of an insertion that must not fail halfway, geometrically.

#include <algorithm>
#include <cstddef>
#include <vector>

namespace isoline::component::runtime
{

/// Makes room for one more element of @p elements, growing it geometrically: reserve(size() + 1) alone would
/// grow it by one element each time, which copies it whole on every insertion, quadratic in all.
/// @param elements The vector.
/// @throws std::bad_alloc When it cannot grow; it is unchanged then.
template <typename T>
void reserveOneMore(std::vector<T>& elements)
{
    if (elements.size() == elements.capacity())
        elements.reserve(std::max(std::size_t { 8 }, 2 * elements.capacity()));
}

} // namespace isoline::component::runtime
