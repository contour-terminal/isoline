// SPDX-License-Identifier: Apache-2.0
#pragma once

// Unsigned 32-bit division by a constant, as multiplication: the plan a target lowers `i32.div_u` and
// `i32.rem_u` by a nonzero constant divisor to, in 64-bit registers and with no divide instruction, no
// fixed registers and no zero-divisor trap (Granlund and Montgomery, "Division by Invariant Integers using
// Multiplication", 1994; Hacker's Delight, 2nd ed., §10-8). Every plan is exact for every 32-bit dividend,
// which ConstantDivision_test.cpp checks against the divide itself. Target-independent: each target emits
// the plan's steps in its own instructions.

#include <bit>
#include <cstdint>
#include <optional>
#include <ranges>

namespace isoline::compiler::machine
{

/// How a plan computes the quotient of a zero-extended 32-bit dividend x.
enum class UnsignedDivisionKind : uint8_t
{
    Shift,       ///< A power of two: x >> shift.
    Multiply,    ///< (x * multiplier) >> shift, the product in 64 bits (multiplier < 2^32).
    MultiplyAdd, ///< (x + ((x * multiplier) >> 32)) >> shift: a 33-bit multiplier 2^32 + multiplier.
};

/// The plan of one constant divisor.
struct UnsignedDivision32
{
    UnsignedDivisionKind kind = UnsignedDivisionKind::Shift; ///< How the quotient is computed.
    uint32_t divisor = 1;    ///< The divisor, for the remainder x − q·divisor.
    uint32_t multiplier = 0; ///< The multiplier (Multiply, MultiplyAdd).
    uint8_t shift = 0;       ///< The final right shift.

    [[nodiscard]] constexpr bool operator==(UnsignedDivision32 const&) const noexcept = default;
};

/// The plan of dividing by @p divisor.
/// @return The plan, or nothing for a zero divisor (which traps, so it keeps its divide).
[[nodiscard]] constexpr std::optional<UnsignedDivision32> unsignedDivision32(uint32_t divisor) noexcept
{
    if (divisor == 0)
        return std::nullopt;
    auto const wide = uint64_t { divisor };
    // l = ceil(log2(divisor)): the bits a quotient's error budget scales by.
    auto const bits = static_cast<uint8_t>(std::bit_width(divisor - 1));
    if (std::has_single_bit(divisor))
        return UnsignedDivision32 { .kind = UnsignedDivisionKind::Shift, .divisor = divisor, .shift = bits };
    // The smallest p in [32, 32 + l) whose m = ceil(2^p / d) fits 32 bits and satisfies m·d − 2^p ≤ 2^(p−32):
    // then floor(x·m / 2^p) = floor(x / d) for every x < 2^32 (Hacker's Delight, Theorem DC2U).
    for (auto const power: std::views::iota(uint8_t { 32 }, static_cast<uint8_t>(32 + bits)))
    {
        auto const multiplier = ((uint64_t { 1 } << power) / wide) + 1;
        auto const error = (multiplier * wide) - (uint64_t { 1 } << power);
        if (multiplier <= UINT32_MAX && error <= (uint64_t { 1 } << (power - 32)))
            return UnsignedDivision32 { .kind = UnsignedDivisionKind::Multiply,
                                        .divisor = divisor,
                                        .multiplier = static_cast<uint32_t>(multiplier),
                                        .shift = power };
    }
    // Otherwise p = 32 + l with the 33-bit m = 2^32 + floor(2^32 · (2^l − d) / d) + 1: x·m / 2^32 is
    // x + x·(m − 2^32) / 2^32, which fits 33 bits, so the sum stays in a 64-bit register.
    auto const excess = (uint64_t { 1 } << bits) - wide; // < d ≤ 2^32, so excess · 2^32 fits 64 bits.
    return UnsignedDivision32 { .kind = UnsignedDivisionKind::MultiplyAdd,
                                .divisor = divisor,
                                .multiplier = static_cast<uint32_t>(((excess << 32) / wide) + 1),
                                .shift = bits };
}

/// The quotient @p plan computes of @p dividend, step by step as a target emits it.
[[nodiscard]] constexpr uint32_t quotientOf(UnsignedDivision32 const& plan, uint32_t dividend) noexcept
{
    auto const x = uint64_t { dividend };
    switch (plan.kind)
    {
        case UnsignedDivisionKind::Shift: return static_cast<uint32_t>(x >> plan.shift);
        case UnsignedDivisionKind::Multiply:
            return static_cast<uint32_t>((x * plan.multiplier) >> plan.shift);
        case UnsignedDivisionKind::MultiplyAdd:
            return static_cast<uint32_t>((x + ((x * plan.multiplier) >> 32)) >> plan.shift);
    }
    return 0; // uncovered(division-kind-without-case)
}

/// The remainder @p plan computes of @p dividend: x − q·divisor, or x & (divisor − 1) for a power of two.
[[nodiscard]] constexpr uint32_t remainderOf(UnsignedDivision32 const& plan, uint32_t dividend) noexcept
{
    if (plan.kind == UnsignedDivisionKind::Shift)
        return dividend & (plan.divisor - 1);
    return dividend - (quotientOf(plan, dividend) * plan.divisor);
}

} // namespace isoline::compiler::machine
