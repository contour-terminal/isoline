// SPDX-License-Identifier: Apache-2.0
#include <isoline/json/detail/RealNumber.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

namespace isoline::json::detail
{

namespace
{
    /// The significant digits that decide how any decimal number rounds. A point halfway between two doubles
    /// has at most as many, those of (2^54 - 1) * 2^-1075, so of the digits after them only whether one is
    /// not zero matters. Microsoft's std::strtod() reads no more, either.
    constexpr auto MaxDigits = std::size_t { 768 };

    /// Where a written exponent saturates: far beyond the digits of any text, and far from overflowing the
    /// sums it enters.
    constexpr auto WrittenExponentBound = int64_t { 1'000'000'000'000'000 };

    /// Where the exponent of the significant digits saturates: with at most MaxDigits of them, the number
    /// is zero or infinite well before.
    constexpr auto ExponentBound = int64_t { 100'000 };

    /// The powers of ten a double holds exactly.
    constexpr auto ExactPowersOfTen =
        std::to_array<double>({ 1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
                                1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22 });

    /// The most digits every number of which a double holds exactly.
    constexpr auto ExactDigits = std::size_t { 15 };

    /// A number without its sign: digits * 10^exponent.
    struct Decimal
    {
        /// The significant digits, then room for `e`, the exponent and the terminating NUL.
        std::array<char, MaxDigits + 16> digits {};
        std::size_t count = 0; ///< How many digits there are; none for zero.
        int64_t exponent = 0;  ///< The power of ten of the last one.
    };

    /// Reads the exponent of a number, the text after its `e`.
    int64_t writtenExponent(std::string_view text) noexcept
    {
        auto const isNegative = text.front() == '-';
        if (isNegative || text.front() == '+')
            text.remove_prefix(1);
        auto magnitude = int64_t { 0 };
        for (auto const digit: text)
            magnitude = std::min((magnitude * 10) + (digit - '0'), WrittenExponentBound);
        return isNegative ? -magnitude : magnitude;
    }

    /// Takes a number without its sign apart.
    Decimal decimalOf(std::string_view number) noexcept
    {
        auto const marker = std::min(number.find_first_of("eE"), number.size());
        auto decimal = Decimal {};
        auto fractionDigits = int64_t { 0 };
        auto droppedDigits = int64_t { 0 };
        auto isFraction = false;
        auto hasDroppedMore = false;
        for (auto const character: number.substr(0, marker))
        {
            if (character == '.')
            {
                isFraction = true;
                continue;
            }
            fractionDigits += isFraction ? 1 : 0;
            if (decimal.count == 0 && character == '0')
                continue;
            if (decimal.count < MaxDigits)
                decimal.digits[decimal.count++] = character;
            else
            {
                ++droppedDigits;
                hasDroppedMore = hasDroppedMore || character != '0';
            }
        }
        // The last digit of a point halfway between two doubles, written out to MaxDigits, is 5 or 0. A
        // number a little above such a point gets the next digit, which is on the same side of every such
        // point as the number, and on none; a number with another last digit is so already.
        if (auto& last = decimal.digits[MaxDigits - 1]; hasDroppedMore && (last == '0' || last == '5'))
            ++last;
        auto const written = marker < number.size() ? writtenExponent(number.substr(marker + 1)) : 0;
        decimal.exponent =
            std::clamp(written - fractionDigits + droppedDigits, -ExponentBound, ExponentBound);
        return decimal;
    }

    /// Rounds a number without its sign.
    double nearestDoubleOf(Decimal decimal) noexcept
    {
        if (decimal.count == 0)
            return 0.0;
        auto const power = static_cast<std::size_t>(std::abs(decimal.exponent));
        if (decimal.count <= ExactDigits && power < ExactPowersOfTen.size())
        {
            // Both operands are exact, so the one operation rounds correctly.
            auto significand = int64_t { 0 };
            for (auto const digit: std::string_view(decimal.digits.data(), decimal.count))
                significand = (significand * 10) + (digit - '0');
            auto const exact = static_cast<double>(significand);
            return decimal.exponent < 0 ? exact / ExactPowersOfTen[power] : exact * ExactPowersOfTen[power];
        }
        // std::strtod() reads the decimal point the locale has, so it gets a number without one. It is used
        // rather than std::from_chars(), which Apple's libc++ lacks for floating-point numbers.
        auto* const marker = decimal.digits.data() + decimal.count;
        *marker = 'e';
        auto* const end = decimal.digits.data() + decimal.digits.size() - 1;
        *std::to_chars(marker + 1, end, decimal.exponent).ptr = '\0';
        return std::strtod(decimal.digits.data(), nullptr);
    }
} // namespace

double nearestDouble(std::string_view number) noexcept
{
    auto const isNegative = number.starts_with('-');
    auto const magnitude = nearestDoubleOf(decimalOf(number.substr(isNegative ? 1 : 0)));
    return isNegative ? -magnitude : magnitude;
}

} // namespace isoline::json::detail
