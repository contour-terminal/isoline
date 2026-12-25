// SPDX-License-Identifier: Apache-2.0
#pragma once

// The lane operations of the SIMD meanings (#537): what Wasm's integer vector instructions compute of one
// lane, or of a whole vector, built of machine/Meaning.hpp's operations, so that an IR operation's meaning
// (intermediate/OperationMeaningsSimd.def) and a target instruction's (x86_64/Meanings.def,
// arm64/Meanings.def) state a saturation, a rounding average or a narrowing once. Each is checked against
// numerics/SimdLanes.hpp's kernels by OperationMeanings.everySimdIntegerOperationAgreesWithNumerics.

#include <core/Assert.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/compiler/machine/Meaning.hpp>

namespace isoline::compiler::machine::meaning
{

/// @return Every bit of @p width set: a constant, built as the complement of zero so that it may be 128 bits.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> onesOf(MeaningBuilder<N>& build, uint8_t width)
{
    return bitNot(build.constant(0, width));
}

/// @return The constant @p value at @p like's width.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> constantLike(MeaningTerm<N> like, uint64_t value)
{
    return like.builder->constant(value, like.width);
}

/// @return 1 when @p value > @p bound in two's complement, else 0: signedLess() of the two exchanged.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> signedGreater(MeaningTerm<N> value, MeaningTerm<N> bound)
{
    return signedLess(bound, value);
}

/// @return 1 when @p value > @p bound as unsigned integers, else 0: unsignedLess() of the two exchanged.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> unsignedGreater(MeaningTerm<N> value, MeaningTerm<N> bound)
{
    return unsignedLess(bound, value);
}

/// @return min_s: @p lhs where it is less than @p rhs in two's complement, else @p rhs.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> signedMin(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
{
    return ifThenElse(signedLess(lhs, rhs), lhs, rhs);
}

/// @return max_s: @p lhs where @p rhs is less than it in two's complement, else @p rhs.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> signedMax(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
{
    return ifThenElse(signedGreater(lhs, rhs), lhs, rhs);
}

/// @return min_u: @p lhs where it is less than @p rhs as unsigned integers, else @p rhs.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> unsignedMin(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
{
    return ifThenElse(unsignedLess(lhs, rhs), lhs, rhs);
}

/// @return max_u: @p lhs where @p rhs is less than it as unsigned integers, else @p rhs.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> unsignedMax(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
{
    return ifThenElse(unsignedGreater(lhs, rhs), lhs, rhs);
}

/// @return neg: 0 - @p value, modulo 2^width.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> negate(MeaningTerm<N> value)
{
    return sub(constantLike(value, 0), value);
}

/// @return abs: @p value's magnitude in two's complement; the least value stays itself.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> absolute(MeaningTerm<N> value)
{
    return ifThenElse(signedLess(value, constantLike(value, 0)), negate(value), value);
}

/// The signed value @p value, of more than @p bits bits, clamped to the range of a signed integer of @p bits
/// bits: its low @p bits bits where it is in range, else the least or greatest such value.
/// @param value A two's complement value of at most 64 bits.
/// @param bits The narrower width.
/// @return Its term, @p bits wide.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> clampedSigned(MeaningTerm<N> value, uint8_t bits)
{
    Require(bits < value.width && value.width <= 64);
    auto const wideMask = value.width == 64 ? ~uint64_t { 0 } : (uint64_t { 1 } << value.width) - 1U;
    auto const greatest = (uint64_t { 1 } << (bits - 1U)) - 1U;
    auto const least = wideMask & ~greatest;
    auto& build = *value.builder;
    auto const low = extract(value, static_cast<uint8_t>(bits - 1U), 0);
    return ifThenElse(
        signedLess(value, constantLike(value, least)),
        build.constant(greatest + 1U, bits),
        ifThenElse(signedLess(constantLike(value, greatest), value), build.constant(greatest, bits), low));
}

/// The signed value @p value, of more than @p bits bits, clamped to the range of an unsigned integer of
/// @p bits bits: 0 where it is negative, all ones where it is above them, else its low @p bits bits.
/// @param value A two's complement value of at most 64 bits.
/// @param bits The narrower width.
/// @return Its term, @p bits wide.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> clampedUnsigned(MeaningTerm<N> value, uint8_t bits)
{
    Require(bits < value.width && value.width <= 64);
    auto const greatest = (uint64_t { 1 } << bits) - 1U;
    auto& build = *value.builder;
    auto const low = extract(value, static_cast<uint8_t>(bits - 1U), 0);
    return ifThenElse(
        signedLess(value, constantLike(value, 0)),
        build.constant(0, bits),
        ifThenElse(signedLess(constantLike(value, greatest), value), build.constant(greatest, bits), low));
}

/// @return add_sat_s: @p lhs + @p rhs, both signed, clamped to their width's range.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> addSaturatedSigned(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
{
    auto const wide = static_cast<uint8_t>(lhs.width + 1U);
    return clampedSigned(add(signExtend(lhs, wide), signExtend(rhs, wide)), lhs.width);
}

/// @return sub_sat_s: @p lhs - @p rhs, both signed, clamped to their width's range.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> subSaturatedSigned(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
{
    auto const wide = static_cast<uint8_t>(lhs.width + 1U);
    return clampedSigned(sub(signExtend(lhs, wide), signExtend(rhs, wide)), lhs.width);
}

/// @return add_sat_u: @p lhs + @p rhs, all ones where the sum carries out.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> addSaturatedUnsigned(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
{
    auto const width = lhs.width;
    auto const total = add(zeroExtend(lhs, static_cast<uint8_t>(width + 1U)),
                           zeroExtend(rhs, static_cast<uint8_t>(width + 1U)));
    return ifThenElse(extract(total, width, width),
                      onesOf(*lhs.builder, width),
                      extract(total, static_cast<uint8_t>(width - 1U), 0));
}

/// @return sub_sat_u: @p lhs - @p rhs, 0 where @p rhs is the greater.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> subSaturatedUnsigned(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
{
    return ifThenElse(unsignedLess(lhs, rhs), constantLike(lhs, 0), sub(lhs, rhs));
}

/// @return avgr_u: (@p lhs + @p rhs + 1) / 2 as unsigned integers, without overflow.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> averageRounded(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
{
    auto const width = lhs.width;
    auto const wide = static_cast<uint8_t>(width + 1U);
    auto const total = add(add(zeroExtend(lhs, wide), zeroExtend(rhs, wide)), lhs.builder->constant(1, wide));
    return extract(lshr(total, lhs.builder->constant(1, wide)), static_cast<uint8_t>(width - 1U), 0);
}

/// @return q15mulr_sat_s: the 16-bit lanes' Q15 product, (lhs × rhs + 0x4000) >> 15, saturated.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> q15MulRoundSaturated(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
{
    Require(lhs.width == 16);
    auto const product = mul(signExtend(lhs, 32), signExtend(rhs, 32));
    auto const rounded = ashr(add(product, lhs.builder->constant(0x4000, 32)), lhs.builder->constant(15, 32));
    return clampedSigned(rounded, 16);
}

/// The relaxed dot products' pair sum ([N]'s ivdotsat): of the two bytes of the 16-bit lanes @p lhs and @p
/// rhs, the products of @p lhs's bytes read signed by @p rhs's read as @p second says, summed and saturated
/// to i16.
/// @return Its term, 16 bits wide.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> dotPairSaturated(MeaningTerm<N> lhs,
                                                        MeaningTerm<N> rhs,
                                                        binary::Extension second)
{
    Require(lhs.width == 16 && rhs.width == 16);
    auto const product = [&](uint8_t low) {
        auto const high = static_cast<uint8_t>(low + 7U);
        auto const byte = extract(rhs, high, low);
        return mul(signExtend(extract(lhs, high, low), 32),
                   second == binary::Extension::Sign ? signExtend(byte, 32) : zeroExtend(byte, 32));
    };
    return clampedSigned(add(product(0), product(8)), 16);
}

/// A comparison's 1-bit @p holds as a lane: all ones where it holds, else 0.
/// @return Its term, @p laneBits wide.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> laneMask(MeaningTerm<N> holds, uint8_t laneBits)
{
    return signExtend(holds, laneBits);
}

/// @return @p value extended to @p width as @p extension says.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> extended(MeaningTerm<N> value,
                                                uint8_t width,
                                                binary::Extension extension)
{
    return extension == binary::Extension::Sign ? signExtend(value, width) : zeroExtend(value, width);
}

/// The lanes of @p lhs and @p rhs, @p laneBits wide, combined lane by lane.
/// @param combine From two lanes to the result's lane, @p laneBits wide.
/// @return The vector of the results, as wide as @p lhs.
template <std::size_t N, typename Combine>
[[nodiscard]] constexpr MeaningTerm<N> lanewise(MeaningTerm<N> lhs,
                                                MeaningTerm<N> rhs,
                                                uint8_t laneBits,
                                                Combine combine)
{
    return perLane(lhs.width, laneBits, [&](unsigned index) {
        return combine(lane(lhs, index, laneBits), lane(rhs, index, laneBits));
    });
}

/// The lanes of @p value, @p laneBits wide, mapped lane by lane.
/// @param map From a lane to the result's lane, @p laneBits wide.
/// @return The vector of the results, as wide as @p value.
template <std::size_t N, typename Map>
[[nodiscard]] constexpr MeaningTerm<N> lanewise(MeaningTerm<N> value, uint8_t laneBits, Map map)
{
    return perLane(value.width, laneBits, [&](unsigned index) { return map(lane(value, index, laneBits)); });
}

/// The 1-bit @p predicate of each lane of @p value, @p laneBits wide, gathered: lane i's at bit i.
/// @param predicate From a lane to a 1-bit term.
/// @return Its term, as many bits wide as @p value has lanes.
template <std::size_t N, typename Predicate>
[[nodiscard]] constexpr MeaningTerm<N> gatheredLanes(MeaningTerm<N> value,
                                                     uint8_t laneBits,
                                                     Predicate predicate)
{
    auto const lanes = static_cast<unsigned>(value.width / laneBits);
    auto bits = predicate(lane(value, lanes - 1U, laneBits));
    for (auto const index: std::views::iota(0U, lanes - 1U) | std::views::reverse)
        bits = concat(bits, predicate(lane(value, index, laneBits)));
    return bits;
}

/// bitmask: the top bit of each lane of @p value, @p laneBits wide, lane i's at bit i, zero-extended to 32.
/// @return Its term, 32 bits wide.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> laneSignBits(MeaningTerm<N> value, uint8_t laneBits)
{
    auto const lanes = static_cast<unsigned>(value.width / laneBits);
    auto const top = static_cast<uint8_t>(laneBits - 1U);
    auto bits = extract(lane(value, lanes - 1U, laneBits), top, top);
    for (auto const index: std::views::iota(0U, lanes - 1U) | std::views::reverse)
        bits = concat(bits, extract(lane(value, index, laneBits), top, top));
    return zeroExtend(bits, 32);
}

/// all_true: 1 where every lane of @p value, @p laneBits wide, is nonzero, else 0.
/// @return Its term, 1 bit wide.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> everyLaneNonZero(MeaningTerm<N> value, uint8_t laneBits)
{
    auto const lanes = static_cast<unsigned>(value.width / laneBits);
    auto const isNonZero = [&](unsigned index) {
        auto const part = lane(value, index, laneBits);
        return bitNot(equal(part, constantLike(part, 0)));
    };
    auto every = isNonZero(0);
    for (auto const index: std::views::iota(1U, lanes))
        every = bitAnd(every, isNonZero(index));
    return every;
}

/// A lane-wise shift's count as Wasm takes it: @p count modulo @p laneBits, at the lane's width.
/// @param count The shift's i32 count.
/// @param laneBits The lanes' width: 8, 16, 32 or 64.
/// @return Its term, @p laneBits wide.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> laneShiftCount(MeaningTerm<N> count, uint8_t laneBits)
{
    auto const masked = bitAnd(count, constantLike(count, laneBits - 1U));
    if (laneBits <= count.width)
        return extract(masked, static_cast<uint8_t>(laneBits - 1U), 0);
    return zeroExtend(masked, laneBits);
}

/// Byte @p index of @p value, a byte index term: 0 where it is 16 or more (a shift past the width gives 0).
/// @param value A 128-bit vector.
/// @param index A byte's index, 8 bits.
/// @return Its term, 8 bits wide.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> byteAt(MeaningTerm<N> value, MeaningTerm<N> index)
{
    auto const offset = shl(zeroExtend(index, value.width), value.builder->constant(3, value.width));
    return extract(lshr(value, offset), 7, 0);
}

// The lane-index predicates of i8x16.shuffle (#537): what a shuffle pattern's row guarantees of a shuffle's
// sixteen lane indices, each below 32 (0 to 15 the first operand's bytes, 16 to 31 the second's), held as one
// 128-bit value, index i in byte i.

/// @return The 128-bit constant of @p low and @p high.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> constant128(MeaningBuilder<N>& build, uint64_t low, uint64_t high)
{
    return concat(build.constant(high, 64), build.constant(low, 64));
}

/// @return The 128-bit constant of @p byte in every byte.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> everyByte(MeaningBuilder<N>& build, uint8_t byte)
{
    constexpr auto Bytes = uint64_t { 0x0101'0101'0101'0101 };
    return constant128(build, Bytes * byte, Bytes * byte);
}

/// @return The 128-bit constant whose byte i is i: the identity's indices.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> byteRamp(MeaningBuilder<N>& build)
{
    return constant128(build, 0x0706'0504'0302'0100, 0x0F0E'0D0C'0B0A'0908);
}

/// 1 where every lane of @p indices, @p laneBytes wide, is a whole lane of an operand: its first index a
/// multiple of @p laneBytes, the others the next ones.
/// @param laneBytes 1, 2, 4 or 8.
/// @return Its term, 1 bit.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> isWholeLanes(MeaningTerm<N> indices, unsigned laneBytes)
{
    Require(laneBytes >= 1 && laneBytes <= 8);
    auto& build = *indices.builder;
    if (laneBytes == 1)
        return build.constant(1, 1);
    // Per 64-bit half, alike in both: each lane's first byte, a first byte copied to its lane's bytes (a
    // multiplier, whose products stay in their lanes), each byte's place in its lane, and the bits of a
    // lane's first index below its width.
    auto heads = uint64_t { 0 };
    auto spread = uint64_t { 0 };
    auto offsets = uint64_t { 0 };
    auto alignment = uint64_t { 0 };
    for (auto const byte: std::views::iota(0U, 8U))
    {
        if (byte % laneBytes == 0)
        {
            heads |= uint64_t { 0xFF } << (8U * byte);
            alignment |= uint64_t { laneBytes - 1U } << (8U * byte);
        }
        if (byte < laneBytes)
            spread |= uint64_t { 1 } << (8U * byte);
        offsets |= uint64_t { byte % laneBytes } << (8U * byte);
    }
    auto const runs =
        add(mul(bitAnd(indices, constant128(build, heads, heads)), constant128(build, spread, 0)),
            constant128(build, offsets, offsets));
    auto const aligned =
        equal(bitAnd(indices, constant128(build, alignment, alignment)), build.constant(0, 128));
    return bitAnd(equal(indices, runs), aligned);
}

/// 1 where the indices of the bytes @p bytes selects (bit i byte i) all name one operand.
/// @return Its term, 1 bit.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> isOneOperand(MeaningTerm<N> indices, uint16_t bytes = 0xFFFF)
{
    auto& build = *indices.builder;
    auto low = uint64_t { 0 };
    auto high = uint64_t { 0 };
    for (auto const byte: std::views::iota(0U, 16U))
        if (((bytes >> byte) & 1U) != 0)
            (byte < 8 ? low : high) |= uint64_t { 0x10 } << (8U * (byte % 8U));
    auto const operandBits = bitAnd(indices, constant128(build, low, high));
    return bitOr(equal(operandBits, build.constant(0, 128)),
                 equal(operandBits, constant128(build, low, high)));
}

/// 1 where @p indices are consecutive modulo 32, from their first (an ext or a palignr of the two operands,
/// either first), or consecutive modulo 16 within one operand (of one operand with itself).
/// @return Its term, 1 bit.
template <std::size_t N>
[[nodiscard]] constexpr MeaningTerm<N> isConsecutive(MeaningTerm<N> indices)
{
    auto& build = *indices.builder;
    auto const first = mul(bitAnd(indices, constant128(build, 0xFF, 0)), everyByte(build, 1));
    auto const counted = add(first, byteRamp(build));
    auto const acrossTwo = equal(bitAnd(counted, everyByte(build, 0x1F)), indices);
    auto const withinOne = equal(
        bitOr(bitAnd(counted, everyByte(build, 0x0F)), bitAnd(indices, everyByte(build, 0x10))), indices);
    return bitOr(acrossTwo, bitAnd(withinOne, isOneOperand(indices)));
}

/// 1 where @p indices are one of @p candidates.
/// @param candidates Index vectors, each its low and high 64 bits.
/// @return Its term, 1 bit.
template <std::size_t N, std::size_t Count>
[[nodiscard]] constexpr MeaningTerm<N> isOneOf(MeaningTerm<N> indices,
                                               std::array<std::array<uint64_t, 2>, Count> const& candidates,
                                               std::size_t count)
{
    auto& build = *indices.builder;
    auto holds = build.constant(0, 1);
    for (auto const& candidate: std::span(candidates).first(count))
        holds = bitOr(holds, equal(indices, constant128(build, candidate[0], candidate[1])));
    return holds;
}

} // namespace isoline::compiler::machine::meaning
