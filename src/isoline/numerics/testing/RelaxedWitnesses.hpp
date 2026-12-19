// SPDX-License-Identifier: Apache-2.0
#pragma once

// One operand set per relaxed SIMD operator on which every two of its choices differ
// (numerics/RelaxedResults.hpp): written from the wg-3.0 text, not read from the choices, so that a choice
// that computes another's result shows. Shared by the numerics and the reference interpreter's tests.

#include <core/Assert.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>

#include <isoline/binary/Opcode.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/numerics/SimdLanes.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::numerics::testing
{

/// The vector of the four 32-bit lanes @p lanes, lane 0 first.
[[nodiscard]] constexpr runtime::V128 fromLanes32(std::array<uint32_t, 4> lanes) noexcept
{
    return runtime::V128 { .lanes = { lanes[0] | (uint64_t { lanes[1] } << 32U),
                                      lanes[2] | (uint64_t { lanes[3] } << 32U) } };
}

/// The vector of the two 64-bit lanes @p low and @p high.
[[nodiscard]] constexpr runtime::V128 fromLanes64(uint64_t low, uint64_t high) noexcept
{
    return runtime::V128 { .lanes = { low, high } };
}

/// The vector of the 16 bytes @p bytes, byte 0 first.
[[nodiscard]] constexpr runtime::V128 fromBytes(std::array<uint8_t, 16> bytes) noexcept
{
    auto vector = runtime::V128 {};
    for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size()))
        vector.lanes.at(index / 8) |= uint64_t { bytes.at(index) } << ((index % 8) * 8);
    return vector;
}

/// A relaxed operator, and operands on which its choices differ, two by two.
struct RelaxedWitness
{
    binary::Opcode opcode;                 ///< The relaxed operator.
    std::array<runtime::V128, 3> operands; ///< In stack order; as many as it pops are read.
};

namespace witness
{
    inline constexpr auto NanF32 = uint32_t { 0x7FC0'0000 };
    inline constexpr auto OneF32 = uint32_t { 0x3F80'0000 };
    inline constexpr auto NegativeZeroF32 = uint32_t { 0x8000'0000 };
    inline constexpr auto NanF64 = uint64_t { 0x7FF8'0000'0000'0000 };
    inline constexpr auto OneF64 = uint64_t { 0x3FF0'0000'0000'0000 };

    /// 1 + 2^-12, whose square, 1 + 2^-11 + 2^-24, an f32 rounds to 1 + 2^-11 (a tie, to even).
    inline constexpr auto NearOneF32 = uint32_t { 0x3F80'0800 };
    /// 1 + 2^-11.
    inline constexpr auto SquareRoundedF32 = uint32_t { 0x3F80'1000 };
    /// 1 + 2^-27, whose square, 1 + 2^-26 + 2^-54, an f64 rounds to 1 + 2^-26.
    inline constexpr auto NearOneF64 = uint64_t { 0x3FF0'0000'0200'0000 };
    /// 1 + 2^-26.
    inline constexpr auto SquareRoundedF64 = uint64_t { 0x3FF0'0000'0400'0000 };
    inline constexpr auto SignF32 = uint32_t { 0x8000'0000 };
    inline constexpr auto SignF64 = uint64_t { 0x8000'0000'0000'0000 };

    /// relaxed_min and relaxed_max of f32x4: a NaN first, a NaN second, then zeros of opposite signs.
    inline constexpr auto MinMaxF32 = std::array {
        fromLanes32({ NanF32, OneF32, 0, NegativeZeroF32 }),
        fromLanes32({ OneF32, NanF32, NegativeZeroF32, 0 }),
        runtime::V128 {},
    };
    /// relaxed_min and relaxed_max of f64x2: a NaN first, then a NaN second.
    inline constexpr auto MinMaxF64 = std::array {
        fromLanes64(NanF64, OneF64),
        fromLanes64(OneF64, NanF64),
        runtime::V128 {},
    };
    /// relaxed_laneselect: all ones, all zeros, and a mask of mixed bits whose every lane's top bit is clear.
    inline constexpr auto Laneselect = std::array {
        splat<uint64_t>(~uint64_t { 0 }),
        runtime::V128 {},
        splat<uint8_t>(0x0F),
    };
} // namespace witness

/// Every relaxed operator's witness, in opcode order.
inline constexpr auto RelaxedWitnesses = std::to_array<RelaxedWitness>({
    // An index of 16: 0, or byte 0.
    { .opcode = binary::Opcode::I8x16RelaxedSwizzle,
      .operands = { fromBytes({ 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 }),
                    splat<uint8_t>(16),
                    runtime::V128 {} } },
    // A NaN: 0, or 0x80000000 and 0xFFFFFFFF.
    { .opcode = binary::Opcode::I32x4RelaxedTruncF32x4S,
      .operands = { splat<uint32_t>(witness::NanF32), {}, {} } },
    { .opcode = binary::Opcode::I32x4RelaxedTruncF32x4U,
      .operands = { splat<uint32_t>(witness::NanF32), {}, {} } },
    { .opcode = binary::Opcode::I32x4RelaxedTruncF64x2SZero,
      .operands = { splat<uint64_t>(witness::NanF64), {}, {} } },
    { .opcode = binary::Opcode::I32x4RelaxedTruncF64x2UZero,
      .operands = { splat<uint64_t>(witness::NanF64), {}, {} } },
    // (1 + 2^-k)^2 - (1 + 2^-(k - 1)): fused, the bit the rounded square lost; unfused, 0.
    { .opcode = binary::Opcode::F32x4RelaxedMadd,
      .operands = { splat<uint32_t>(witness::NearOneF32),
                    splat<uint32_t>(witness::NearOneF32),
                    splat<uint32_t>(witness::SquareRoundedF32 | witness::SignF32) } },
    { .opcode = binary::Opcode::F32x4RelaxedNmadd,
      .operands = { splat<uint32_t>(witness::NearOneF32),
                    splat<uint32_t>(witness::NearOneF32),
                    splat<uint32_t>(witness::SquareRoundedF32) } },
    { .opcode = binary::Opcode::F64x2RelaxedMadd,
      .operands = { splat<uint64_t>(witness::NearOneF64),
                    splat<uint64_t>(witness::NearOneF64),
                    splat<uint64_t>(witness::SquareRoundedF64 | witness::SignF64) } },
    { .opcode = binary::Opcode::F64x2RelaxedNmadd,
      .operands = { splat<uint64_t>(witness::NearOneF64),
                    splat<uint64_t>(witness::NearOneF64),
                    splat<uint64_t>(witness::SquareRoundedF64) } },
    { .opcode = binary::Opcode::I8x16RelaxedLaneselect, .operands = witness::Laneselect },
    { .opcode = binary::Opcode::I16x8RelaxedLaneselect, .operands = witness::Laneselect },
    { .opcode = binary::Opcode::I32x4RelaxedLaneselect, .operands = witness::Laneselect },
    { .opcode = binary::Opcode::I64x2RelaxedLaneselect, .operands = witness::Laneselect },
    { .opcode = binary::Opcode::F32x4RelaxedMin, .operands = witness::MinMaxF32 },
    { .opcode = binary::Opcode::F32x4RelaxedMax, .operands = witness::MinMaxF32 },
    { .opcode = binary::Opcode::F64x2RelaxedMin, .operands = witness::MinMaxF64 },
    { .opcode = binary::Opcode::F64x2RelaxedMax, .operands = witness::MinMaxF64 },
    // 0x8000 * 0x8000: 0x7FFF, or 0x8000.
    { .opcode = binary::Opcode::I16x8RelaxedQ15mulrS,
      .operands = { splat<uint16_t>(0x8000), splat<uint16_t>(0x8000), {} } },
    // Lane 0, -128 * -128 twice: 0x8000 wrapped or saturated unsigned, 0x7FFF saturated signed; lane 1,
    // 1 * -1: -1 signed, 255 unsigned.
    { .opcode = binary::Opcode::I16x8RelaxedDotI8x16I7x16S,
      .operands = { fromBytes({ 0x80, 0x80, 1, 0 }), fromBytes({ 0x80, 0x80, 0xFF, 0 }), {} } },
    // Lane 0, -128 * -128 four times: 65536 signed exact, 65534 signed saturated, -65536 unsigned;
    // lane 1, -128 * 255 twice: 256 signed, -32768 unsigned saturated, -65280 unsigned exact.
    { .opcode = binary::Opcode::I32x4RelaxedDotI8x16I7x16AddS,
      .operands = { fromBytes({ 0x80, 0x80, 0x80, 0x80, 0x80, 0x80 }),
                    fromBytes({ 0x80, 0x80, 0x80, 0x80, 0xFF, 0xFF }),
                    {} } },
});

/// The witness of @p opcode: its operands, as many as it pops.
/// Precondition (checked): @p opcode is relaxed.
/// @param opcode A relaxed operator.
/// @return Its witness's operands.
[[nodiscard]] inline std::span<runtime::V128 const> witnessOf(binary::Opcode opcode) noexcept
{
    auto const& witness = RelaxedWitnesses.at(relaxedIndexOf(opcode));
    Require(witness.opcode == opcode);
    return std::span<runtime::V128 const> { witness.operands }.first(
        binary::signatureInfo(binary::opcodeInfo(opcode).signature).paramCount);
}

} // namespace isoline::numerics::testing
