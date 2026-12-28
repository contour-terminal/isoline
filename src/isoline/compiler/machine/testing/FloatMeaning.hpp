// SPDX-License-Identifier: Apache-2.0
#pragma once

// The float building blocks of a meaning (#538): what an IEEE 754 binary32 or binary64 value's bits say, as
// bit-vector predicates a solver checks without a kernel (a NaN, a zero, the open interval a truncation
// converts), and the NaN rules, which say how far a lowering's NaN may differ from the one a meaning
// computes. Arithmetic, square root, rounding, min and max, conversions and comparisons stay MeaningOp::Apply
// of their numeric kernel (#528's E4): #538 rules proofs about floats out, so only these bit facts are exact.

#include <core/Assert.hpp>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <ranges>

#include <isoline/compiler/machine/LaneMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>

namespace isoline::compiler::machine
{

/// How a float meaning's NaN results bind a lowering (#538's IEEE semantics).
enum class NanRule : uint8_t
{
    /// Bit for bit: the result is the meaning's, NaN or not (bit operations, comparisons, conversions to
    /// integers, a relaxed choice that returns an operand's bits).
    Exact,
    /// A NaN result may be any NaN: where the meaning's result (a lane of it) is a NaN, a lowering's is a NaN
    /// of any payload and sign; elsewhere it is the meaning's, bit for bit. The meaning states the predicate
    /// (OperationMeaning::accepts), so that a solver checks it too.
    AnyNan,
    /// The canonicalizeNan rows ExecutionMode::Deterministic inserts after an AnyNan result: exact, the
    /// canonical NaN for every NaN.
    CanonicalWhenDeterministic,
};

namespace meaning
{
    /// The mantissa bits of a float of @p width bits: 23 for binary32, 52 for binary64.
    [[nodiscard]] constexpr uint8_t mantissaBitsOf(uint8_t width)
    {
        Require(width == 32 || width == 64);
        return width == 32 ? uint8_t { 23 } : uint8_t { 52 };
    }

    /// The canonical NaN of a float of @p width bits: quiet, positive, no other payload bit.
    [[nodiscard]] constexpr uint64_t canonicalNanOf(uint8_t width)
    {
        Require(width == 32 || width == 64);
        return width == 32 ? uint64_t { 0x7FC0'0000 } : uint64_t { 0x7FF8'0000'0000'0000 };
    }

    /// The bits of @p value but its sign: its magnitude, an unsigned integer that orders the non-NaN values
    /// of one sign as their floats.
    /// @return Its term, one bit narrower than @p value.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> floatMagnitude(MeaningTerm<N> value)
    {
        return extract(value, static_cast<uint8_t>(value.width - 2U), 0);
    }

    /// Whether the float @p value is negative, its sign bit (also of -0 and of a NaN), 1 bit.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> floatSign(MeaningTerm<N> value)
    {
        auto const top = static_cast<uint8_t>(value.width - 1U);
        return extract(value, top, top);
    }

    /// Whether the float @p value is a NaN: its exponent all ones and its mantissa not zero, 1 bit.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> isNan(MeaningTerm<N> value)
    {
        auto const width = value.width;
        auto const mantissaBits = mantissaBitsOf(width);
        auto const exponentBits = static_cast<uint8_t>(width - 1U - mantissaBits);
        auto const exponent = extract(value, static_cast<uint8_t>(width - 2U), mantissaBits);
        auto const mantissa = extract(value, static_cast<uint8_t>(mantissaBits - 1U), 0);
        auto const exponentAllOnes =
            equal(exponent, value.builder->constant((uint64_t { 1 } << exponentBits) - 1U, exponentBits));
        auto const mantissaZero = equal(mantissa, value.builder->constant(0, mantissaBits));
        return bitAnd(exponentAllOnes, bitNot(mantissaZero));
    }

    /// Whether the float @p value is a zero, +0 or -0, 1 bit.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> isFloatZero(MeaningTerm<N> value)
    {
        auto const magnitude = floatMagnitude(value);
        return equal(magnitude, value.builder->constant(0, magnitude.width));
    }

    /// Whether the float @p value lies strictly between the floats @p lower, a negative one, and @p upper, a
    /// positive one (their bits, of @p value's width): by sign and magnitude, so that -0 and +0 are inside
    /// any such interval, and a NaN, whose magnitude exceeds every finite one, is outside it. 1 bit.
    /// @param value A float.
    /// @param lower The exclusive lower bound's bits; its sign set.
    /// @param upper The exclusive upper bound's bits; its sign clear.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> isInsideOpenInterval(MeaningTerm<N> value,
                                                                uint64_t lower,
                                                                uint64_t upper)
    {
        auto const width = value.width;
        auto const signBit = uint64_t { 1 } << (width - 1U);
        Require((lower & signBit) != 0 && (upper & signBit) == 0);
        auto const magnitude = floatMagnitude(value);
        auto const build = value.builder;
        return ifThenElse(floatSign(value),
                          unsignedLess(magnitude, build->constant(lower & ~signBit, magnitude.width)),
                          unsignedLess(magnitude, build->constant(upper, magnitude.width)));
    }

    /// @p value, or the canonical NaN of its width where it is a NaN: canonicalizeNan.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> canonicalized(MeaningTerm<N> value)
    {
        return ifThenElse(
            isNan(value), value.builder->constant(canonicalNanOf(value.width), value.width), value);
    }

    /// The 1-bit predicate of NanRule::AnyNan: whether @p actual is a result the meaning @p expected allows,
    /// lane by lane of @p laneBits bits: where @p expected's lane is a NaN, @p actual's is any NaN; elsewhere
    /// the two lanes are equal.
    /// @param expected The meaning's result.
    /// @param actual The result checked, of its width.
    /// @param laneBits Its float lanes' width, 32 or 64; the whole value for a scalar.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> isAllowedUnderAnyNan(MeaningTerm<N> expected,
                                                                MeaningTerm<N> actual,
                                                                uint8_t laneBits)
    {
        Require(expected.builder == actual.builder && expected.width == actual.width
                && expected.width % laneBits == 0);
        auto const laneAllowed = [&](unsigned index) {
            auto const want = lane(expected, index, laneBits);
            auto const got = lane(actual, index, laneBits);
            return ifThenElse(isNan(want), isNan(got), equal(got, want));
        };
        auto allowed = laneAllowed(0);
        for (auto const index: std::views::iota(1U, static_cast<unsigned>(expected.width / laneBits)))
            allowed = bitAnd(allowed, laneAllowed(index));
        return allowed;
    }

    /// The scalar kernel @p kernel applied lane by lane: each lane of @p laneBits bits of the result the
    /// kernel of the operands' lanes.
    template <std::size_t N, std::same_as<MeaningTerm<N>>... Rest>
    [[nodiscard]] constexpr MeaningTerm<N> applyPerLane(numerics::NumericKernel kernel,
                                                        uint8_t laneBits,
                                                        MeaningTerm<N> first,
                                                        Rest... rest)
    {
        return perLane(first.width, laneBits, [&](unsigned index) {
            return apply(kernel, lane(first, index, laneBits), lane(rest, index, laneBits)...);
        });
    }

} // namespace meaning

} // namespace isoline::compiler::machine
