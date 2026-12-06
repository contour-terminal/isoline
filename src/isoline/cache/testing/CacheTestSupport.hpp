// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file
/// What the cache's test cases share beyond isoline::testing's file-system fixtures: a counting random
/// source.

#include <core/Random.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

namespace isoline::cache::testing
{

/// An IRandom that hands out a counter's bytes, starting at a seed, and counts what it was asked for.
class CountingRandom final: public core::IRandom
{
  public:
    /// @param seed The first byte it hands out.
    explicit CountingRandom(std::uint8_t seed) noexcept: _next { seed } {}

    /// Fills @p out with the next bytes of the counter.
    /// @param out The bytes to fill.
    void fill(std::span<std::byte> out) override;

    /// @return How many fills were asked for.
    [[nodiscard]] std::size_t fills() const noexcept { return _fills; }

    /// @return How many bytes were handed out.
    [[nodiscard]] std::size_t bytes() const noexcept { return _bytes; }

  private:
    std::uint8_t _next;     ///< The next byte handed out.
    std::size_t _fills = 0; ///< How many fills were asked for.
    std::size_t _bytes = 0; ///< How many bytes were handed out.
};

} // namespace isoline::cache::testing
