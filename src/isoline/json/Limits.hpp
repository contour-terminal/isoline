// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace isoline::json
{

/// The caps on what reading a JSON text may cost.
///
/// The text is input its reader may not control: what reading holds grows with the text, and these caps bound
/// it, so that a hostile text costs an error, never memory or time beyond them.
struct Limits
{
    /// The deepest nesting of arrays and objects accepted; a text that is one array has depth 1. No operation
    /// on a Value recurses, so a caller may raise it freely.
    std::size_t maxDepth = 128;

    /// The largest text accepted, in bytes. One of 4 GiB or more is refused whatever this says: a Position
    /// keeps 32 bits of a line and of a column.
    std::size_t maxBytes = std::size_t { 16 } << 20U;

    /// The most values one text may hold, arrays and objects among them. An empty array takes three bytes of
    /// text and some 50 bytes of memory, so that the size of the text alone would bound the memory loosely.
    std::size_t maxValues = 1'000'000;
};

/// The size of the largest text reading accepts within @p limits, in bytes: Limits::maxBytes, but never so
/// many that a line or a column, that after the text's end included, does not fit a Position.
/// @param limits The limits.
/// @return The size.
[[nodiscard]] constexpr std::size_t acceptedBytes(Limits const& limits) noexcept
{
    return std::min(limits.maxBytes, static_cast<std::size_t>(std::numeric_limits<uint32_t>::max() - 1));
}

} // namespace isoline::json
