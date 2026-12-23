// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/Wide.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

namespace isoline::symbols::detail
{

namespace
{

    /// The number as digits of 32 bits, the lowest first.
    using Limbs = std::array<uint32_t, 4>;

    [[nodiscard]] Limbs limbsOf(Wide const& number) noexcept
    {
        return { static_cast<uint32_t>(number.low),
                 static_cast<uint32_t>(number.low >> 32U),
                 static_cast<uint32_t>(number.high),
                 static_cast<uint32_t>(number.high >> 32U) };
    }

    [[nodiscard]] Wide wideOf(Limbs const& limbs) noexcept
    {
        return { .low = limbs[0] | (uint64_t { limbs[1] } << 32U),
                 .high = limbs[2] | (uint64_t { limbs[3] } << 32U) };
    }

    /// The value of a digit; a number no base has for another character.
    [[nodiscard]] constexpr uint32_t digitOf(char character) noexcept
    {
        if (character >= '0' && character <= '9')
            return static_cast<uint32_t>(character - '0');
        if (character >= 'a' && character <= 'f')
            return static_cast<uint32_t>(character - 'a') + 10;
        if (character >= 'A' && character <= 'F')
            return static_cast<uint32_t>(character - 'A') + 10;
        return std::numeric_limits<uint32_t>::max();
    }

} // namespace

Wide Wide::lowest(uint32_t count) const noexcept
{
    auto const mask = [](uint32_t bits) {
        return bits >= 64 ? std::numeric_limits<uint64_t>::max() : (uint64_t { 1 } << bits) - 1;
    };
    return { .low = low & mask(count), .high = high & (count <= 64 ? 0 : mask(count - 64)) };
}

Wide Wide::extended(uint32_t count, Signedness signedness) const noexcept
{
    auto const number = lowest(count);
    if (signedness == Signedness::Unsigned || count == 0 || count >= Bits || !testBit(count - 1))
        return number;
    auto const all = std::numeric_limits<uint64_t>::max();
    auto const ones = Wide { .low = all, .high = all }.lowest(count);
    return { .low = number.low | ~ones.low, .high = number.high | ~ones.high };
}

Wide Wide::negated() const noexcept
{
    return { .low = ~low + 1, .high = ~high + (low == 0 ? 1U : 0U) };
}

std::array<std::byte, 16> Wide::bytes() const noexcept
{
    auto result = std::array<std::byte, 16> {};
    for (auto const index: std::views::iota(0U, 8U))
    {
        result[index] = static_cast<std::byte>(low >> (8 * index));
        result[index + 8] = static_cast<std::byte>(high >> (8 * index));
    }
    return result;
}

Wide Wide::of(std::array<std::byte, 16> const& bytes) noexcept
{
    auto result = Wide {};
    for (auto const index: std::views::iota(0U, 8U))
    {
        result.low |= std::to_integer<uint64_t>(bytes[index]) << (8 * index);
        result.high |= std::to_integer<uint64_t>(bytes[index + 8]) << (8 * index);
    }
    return result;
}

std::string Wide::decimal(Signedness signedness) const
{
    auto const isNegative = signedness == Signedness::Signed && testBit(Bits - 1);
    auto limbs = limbsOf(isNegative ? negated() : *this);
    auto text = std::string {};
    do
    {
        auto remainder = uint64_t { 0 };
        for (auto& limb: limbs | std::views::reverse)
        {
            auto const dividend = (remainder << 32U) | limb;
            limb = static_cast<uint32_t>(dividend / 10);
            remainder = dividend % 10;
        }
        text.push_back(static_cast<char>('0' + remainder));
    } while (std::ranges::any_of(limbs, [](uint32_t limb) { return limb != 0; }));
    if (isNegative)
        text.push_back('-');
    std::ranges::reverse(text);
    return text;
}

std::optional<Wide> Wide::parse(std::string_view digits, uint32_t base) noexcept
{
    if (digits.empty())
        return std::nullopt;
    auto limbs = Limbs {};
    for (auto const character: digits)
    {
        auto carry = uint64_t { digitOf(character) };
        if (carry >= base)
            return std::nullopt;
        for (auto& limb: limbs)
        {
            carry += uint64_t { limb } * base;
            limb = static_cast<uint32_t>(carry);
            carry >>= 32U;
        }
        if (carry != 0)
            return std::nullopt;
    }
    return wideOf(limbs);
}

} // namespace isoline::symbols::detail
