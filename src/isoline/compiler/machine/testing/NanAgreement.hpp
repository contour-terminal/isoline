// SPDX-License-Identifier: Apache-2.0
#pragma once

// Whether a CPU's 128-bit result agrees with an instruction meaning's under the meaning's NaN rule (#538):
// the check every float meaning's CPU test makes, Arm64's and x86-64's alike.

#include <array>
#include <cstdint>
#include <ranges>

#include <isoline/compiler/machine/testing/FloatMeaning.hpp>
#include <isoline/numerics/Float.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::compiler::machine::testing
{

/// Whether the lane at @p index, of @p laneBits, of the 128-bit @p value is a NaN.
[[nodiscard]] inline bool isNanLane(std::array<uint64_t, 2> const& value, unsigned index, unsigned laneBits)
{
    auto const word = value[index * laneBits / 64];
    if (laneBits == 64)
        return numerics::isNan(runtime::F64 { word });
    return numerics::isNan(runtime::F32 { static_cast<uint32_t>(word >> ((index * laneBits) % 64)) });
}

/// Whether the CPU's @p actual agrees with the meaning's @p expected under @p rule: under NanRule::AnyNan a
/// NaN in one of the @p lanes lowest lanes of @p laneBits, the ones the form computes, may be any NaN; every
/// other bit is equal, the lanes above them (a scalar form's copied or zeroed ones) included.
/// @param actual The CPU's result.
/// @param expected The meaning's.
/// @param rule The meaning's NaN rule.
/// @param laneBits Under AnyNan, its float lanes' width: 32 or 64.
/// @param lanes Under AnyNan, how many of them, from the lowest, the form computes.
/// @return Whether the two agree.
[[nodiscard]] inline bool agreesUnderNanRule(std::array<uint64_t, 2> const& actual,
                                             std::array<uint64_t, 2> const& expected,
                                             NanRule rule,
                                             unsigned laneBits,
                                             unsigned lanes)
{
    if (rule != NanRule::AnyNan)
        return actual == expected;
    for (auto const index: std::views::iota(0U, 128U / laneBits))
    {
        auto const word = index * laneBits / 64;
        auto const shift = (index * laneBits) % 64;
        auto const mask = laneBits == 64 ? ~uint64_t { 0 } : uint64_t { 0xFFFF'FFFF } << shift;
        auto const nan = index < lanes && isNanLane(expected, index, laneBits);
        if (nan ? !isNanLane(actual, index, laneBits) : (actual[word] & mask) != (expected[word] & mask))
            return false;
    }
    return true;
}

} // namespace isoline::compiler::machine::testing
