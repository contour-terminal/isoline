// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <limits>

// The arithmetic of the published bounds that turn a store's limits, which an embedder may set to anything,
// into bytes: a bound too large to state is the largest one, never a small one it wrapped to.

namespace isoline::runtime
{

/// @p a × @p b + @p c, saturated at the largest uint64_t.
/// @param a A factor.
/// @param b The other factor.
/// @param c What is added to their product.
/// @return The sum, or the largest uint64_t where it is larger.
[[nodiscard]] constexpr uint64_t multiplyAdd(uint64_t a, uint64_t b, uint64_t c) noexcept
{
    constexpr auto Largest = std::numeric_limits<uint64_t>::max();
    if (a != 0 && b > (Largest - c) / a)
        return Largest;
    return (a * b) + c;
}

} // namespace isoline::runtime
