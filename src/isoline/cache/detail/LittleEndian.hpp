// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace isoline::cache::detail
{

/// @param value A number.
/// @return Its bytes, the least significant first.
[[nodiscard]] constexpr std::array<std::byte, 4> littleEndian(uint32_t value) noexcept
{
    return { std::byte { static_cast<uint8_t>(value) },
             std::byte { static_cast<uint8_t>(value >> 8U) },
             std::byte { static_cast<uint8_t>(value >> 16U) },
             std::byte { static_cast<uint8_t>(value >> 24U) } };
}

} // namespace isoline::cache::detail
