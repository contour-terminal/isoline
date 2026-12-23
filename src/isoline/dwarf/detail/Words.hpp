// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>

namespace isoline::dwarf::detail
{

/// The little-endian number in @p bytes.
/// @param bytes At most 8 bytes; none are 0.
/// @return The number.
[[nodiscard]] constexpr uint64_t wordOf(std::span<std::byte const> bytes) noexcept
{
    constexpr auto BitsPerByte = 8U;
    auto value = uint64_t { 0 };
    for (auto const byte: bytes | std::views::reverse)
        value = (value << BitsPerByte) | std::to_integer<uint64_t>(byte);
    return value;
}

} // namespace isoline::dwarf::detail
