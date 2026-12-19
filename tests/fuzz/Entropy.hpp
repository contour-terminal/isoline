// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>

// What the generators (ModuleGenerator.cpp, ThreadsGenerator.cpp) read their choices from.
namespace isoline::fuzz
{

/// The fuzzer's bytes, read front to back; zero once they run out, which every choice reads as its first
/// case.
class Entropy
{
  public:
    explicit Entropy(std::span<std::byte const> bytes): _bytes { bytes } {}

    /// Whether every byte has been read.
    [[nodiscard]] bool isExhausted() const noexcept { return _offset >= _bytes.size(); }

    /// The next byte, or zero.
    [[nodiscard]] uint8_t byte() noexcept
    {
        if (isExhausted())
            return 0;
        return std::to_integer<uint8_t>(_bytes[_offset++]);
    }

    /// A number below @p bound, from as many bytes as it needs; zero for a bound of 0 or 1.
    [[nodiscard]] uint32_t below(uint64_t bound) noexcept
    {
        if (bound <= 1)
            return 0;
        auto value = uint64_t { byte() };
        auto reach = uint64_t { 0x100 };
        while (reach < bound && reach < (uint64_t { 1 } << 32))
        {
            value = (value << 8U) | byte();
            reach <<= 8U;
        }
        return static_cast<uint32_t>(value % bound);
    }

    /// Whether a one-in-@p chances choice came up.
    [[nodiscard]] bool isOneIn(uint32_t chances) noexcept { return below(chances) == 0; }

    /// 64 bits.
    [[nodiscard]] uint64_t bits() noexcept
    {
        auto value = uint64_t { 0 };
        for ([[maybe_unused]] auto const index: std::views::iota(0, 8))
            value = (value << 8U) | byte();
        return value;
    }

    /// One element of @p choices.
    template <typename T, std::size_t Extent>
    [[nodiscard]] T const& pick(std::span<T const, Extent> choices) noexcept
    {
        return choices[below(choices.size())];
    }

  private:
    std::span<std::byte const> _bytes;
    std::size_t _offset = 0;
};

} // namespace isoline::fuzz
