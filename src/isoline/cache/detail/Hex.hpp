// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace isoline::cache::detail
{

/// The digits every hex name of the cache is spelled with: lowercase only, so one value has one name.
inline constexpr auto LowerHexDigits = std::string_view { "0123456789abcdef" };

/// Appends @p bytes to @p out as two lowercase hex digits each, the high nibble first.
/// @param out Where to append.
/// @param bytes What to spell.
inline void appendLowerHex(std::string& out, std::span<std::byte const> bytes)
{
    for (auto const byte: bytes)
    {
        out += LowerHexDigits[std::to_integer<std::size_t>(byte) >> 4U];
        out += LowerHexDigits[std::to_integer<std::size_t>(byte) & 0xFU];
    }
}

/// @param digit A character.
/// @return The value of a lowercase hex digit; nullopt for anything else.
[[nodiscard]] constexpr std::optional<std::size_t> lowerHexValueOf(char digit) noexcept
{
    auto const position = LowerHexDigits.find(digit);
    if (position == std::string_view::npos)
        return std::nullopt;
    return position;
}

/// @param hex Characters.
/// @return Whether every one of them is a lowercase hex digit.
[[nodiscard]] constexpr bool isLowerHex(std::string_view hex) noexcept
{
    return std::ranges::all_of(hex, [](char digit) { return lowerHexValueOf(digit).has_value(); });
}

/// Reads @p hex, exactly two lowercase hex digits per byte of @p out, into @p out.
/// @param hex The digits.
/// @param out Where the bytes go; left unspecified where the digits are refused.
/// @return @p out's size where every digit was read; nullopt for a wrong length or any other character.
[[nodiscard]] constexpr std::optional<std::size_t> readLowerHex(std::string_view hex,
                                                                std::span<std::byte> out) noexcept
{
    if (hex.size() != 2 * out.size())
        return std::nullopt;
    for (auto& byte: out)
    {
        auto const high = lowerHexValueOf(hex[0]);
        auto const low = lowerHexValueOf(hex[1]);
        if (!high || !low)
            return std::nullopt;
        byte = static_cast<std::byte>((*high << 4U) | *low);
        hex.remove_prefix(2);
    }
    return out.size();
}

} // namespace isoline::cache::detail
