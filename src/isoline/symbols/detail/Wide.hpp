// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace isoline::symbols::detail
{

/// Whether the highest bit of a number says that it is negative.
enum class Signedness : uint8_t
{
    Unsigned,
    Signed,
};

/// 128 bits, as many as the widest scalar of a guest has: the bits of a value, or a number without a sign.
/// Not every compiler the project is built with has a type for it.
struct Wide
{
    /// How many bits it has.
    static constexpr auto Bits = uint32_t { 128 };

    uint64_t low = 0;  ///< Bits 0 to 63.
    uint64_t high = 0; ///< Bits 64 to 127.

    /// Equal when all bits are.
    [[nodiscard]] constexpr bool operator==(Wide const&) const noexcept = default;

    /// Whether no bit is set.
    [[nodiscard]] constexpr bool isZero() const noexcept { return low == 0 && high == 0; }

    /// One of its bits.
    /// @param index Which, less than Bits.
    /// @return Whether it is set.
    [[nodiscard]] constexpr bool testBit(uint32_t index) const noexcept
    {
        return ((index < 64 ? low >> index : high >> (index - 64)) & 1U) != 0;
    }

    /// Its lowest bits.
    /// @param count How many; all from Bits on.
    /// @return Them, with 0 above.
    [[nodiscard]] Wide lowest(uint32_t count) const noexcept;

    /// Its lowest bits as those of a wider number of the same value.
    /// @param count How many the number has.
    /// @param signedness Whether the highest of these is a sign.
    /// @return The number in all bits.
    [[nodiscard]] Wide extended(uint32_t count, Signedness signedness) const noexcept;

    /// The number of the opposite sign, in two's complement.
    [[nodiscard]] Wide negated() const noexcept;

    /// Its bytes, the lowest first.
    [[nodiscard]] std::array<std::byte, 16> bytes() const noexcept;

    /// The number that bytes() gives @p bytes for.
    [[nodiscard]] static Wide of(std::array<std::byte, 16> const& bytes) noexcept;

    /// The number in decimal digits.
    /// @param signedness Whether the highest bit is a sign.
    /// @return The digits, behind a `-` for a negative one.
    [[nodiscard]] std::string decimal(Signedness signedness) const;

    /// Reads digits.
    /// @param digits The digits alone, at least one.
    /// @param base 10 or 16.
    /// @return The number; nothing for anything else and for one of more than Bits.
    [[nodiscard]] static std::optional<Wide> parse(std::string_view digits, uint32_t base) noexcept;
};

} // namespace isoline::symbols::detail
