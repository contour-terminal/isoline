// SPDX-License-Identifier: Apache-2.0
// The meanings of SIMD lanes (LaneMeanings.hpp), built and evaluated as the test runs: each computes, lane
// for lane, what numerics' kernel of an instruction made of it does.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/machine/LaneMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/runtime/Value.hpp>

namespace
{

namespace machine = isoline::compiler::machine;
namespace meaning = isoline::compiler::machine::meaning;
using isoline::binary::Extension;
using isoline::binary::Opcode;
using isoline::runtime::V128;
using machine::BitVector;

/// The most nodes a meaning here has: sixteen lanes of a saturating operation.
constexpr auto Capacity = std::size_t { 1024 };
using Builder = machine::MeaningBuilder<Capacity>;
using Term = machine::MeaningTerm<Capacity>;

/// @p vector as an evaluator's value.
[[nodiscard]] BitVector bitsOf(V128 vector)
{
    return BitVector { .low = vector.lanes[0], .high = vector.lanes[1], .width = 128 };
}

/// @p value, of @p width bits, as an evaluator's value.
[[nodiscard]] BitVector bitsOf(uint64_t value, uint8_t width)
{
    return BitVector { .low = value, .high = 0, .width = width };
}

/// What the term @p build makes of two variables, as wide as @p lhs and @p rhs, computes on them.
template <typename Build>
[[nodiscard]] BitVector computed(Build const& build, BitVector lhs, BitVector rhs)
{
    auto builder = Builder {};
    auto const built = builder.finish(build(builder.variable(0, lhs.width), builder.variable(1, rhs.width)));
    auto const variables = std::array { lhs, rhs };
    return machine::evaluate(built.nodes, built.root, variables);
}

/// Vectors of every lane width's edges (the least and the greatest signed value, 0, all ones, 1), and
/// arbitrary ones.
[[nodiscard]] std::vector<V128> sampleVectors()
{
    auto samples = std::vector<V128> {
        V128 { .lanes = { 0, 0 } },
        V128 { .lanes = { ~uint64_t { 0 }, ~uint64_t { 0 } } },
        V128 { .lanes = { 0x8080'8080'8080'8080, 0x7F7F'7F7F'7F7F'7F7F } },
        V128 { .lanes = { 0x8000'8000'7FFF'7FFF, 0x0001'FFFF'8001'0000 } },
        V128 { .lanes = { 0x8000'0000'7FFF'FFFF, 0x0000'0001'FFFF'FFFF } },
        V128 { .lanes = { 0x8000'0000'0000'0000, 0x7FFF'FFFF'FFFF'FFFF } },
        V128 { .lanes = { 0x0F0E'0D0C'0B0A'0908, 0x1110'FF80'0302'0100 } },
    };
    auto state = uint64_t { 0x9E37'79B9'7F4A'7C15 };
    auto const next = [&state] {
        state = (state * 6364136223846793005U) + 1442695040888963407U;
        return state;
    };
    for ([[maybe_unused]] auto const sample: std::views::iota(0, 8))
    {
        auto const low = next();
        samples.push_back(V128 { .lanes = { low, next() } });
    }
    return samples;
}

/// An instruction whose lanes are each a function of the operands' lanes.
struct BinaryRow
{
    Opcode opcode;               ///< The instruction.
    uint8_t laneBits;            ///< Its lanes' width.
    Term (*combine)(Term, Term); ///< Its result's lane, of the operands' two.
};

/// The same of one operand.
struct UnaryRow
{
    Opcode opcode;     ///< The instruction.
    uint8_t laneBits;  ///< Its lanes' width.
    Term (*map)(Term); ///< Its result's lane, of the operand's.
};

} // namespace

TEST_CASE("Meaning.lanesOfBinaryInstructionsAgreeWithNumerics")
{
    auto const greaterSigned = [](Term lhs, Term rhs) {
        return meaning::laneMask(meaning::signedGreater(lhs, rhs), lhs.width);
    };
    auto const greaterUnsigned = [](Term lhs, Term rhs) {
        return meaning::laneMask(meaning::unsignedGreater(lhs, rhs), lhs.width);
    };
    auto const rows = std::to_array<BinaryRow>({
        { Opcode::I8x16GtS, 8, greaterSigned },
        { Opcode::I64x2GtS, 64, greaterSigned },
        { Opcode::I16x8GtU, 16, greaterUnsigned },
        { Opcode::I8x16MinS, 8, &meaning::signedMin<Capacity> },
        { Opcode::I32x4MinS, 32, &meaning::signedMin<Capacity> },
        { Opcode::I16x8MaxS, 16, &meaning::signedMax<Capacity> },
        { Opcode::I8x16MinU, 8, &meaning::unsignedMin<Capacity> },
        { Opcode::I32x4MaxU, 32, &meaning::unsignedMax<Capacity> },
        { Opcode::I8x16AddSatS, 8, &meaning::addSaturatedSigned<Capacity> },
        { Opcode::I16x8AddSatS, 16, &meaning::addSaturatedSigned<Capacity> },
        { Opcode::I8x16SubSatS, 8, &meaning::subSaturatedSigned<Capacity> },
        { Opcode::I16x8SubSatS, 16, &meaning::subSaturatedSigned<Capacity> },
        { Opcode::I8x16AddSatU, 8, &meaning::addSaturatedUnsigned<Capacity> },
        { Opcode::I16x8AddSatU, 16, &meaning::addSaturatedUnsigned<Capacity> },
        { Opcode::I8x16SubSatU, 8, &meaning::subSaturatedUnsigned<Capacity> },
        { Opcode::I16x8SubSatU, 16, &meaning::subSaturatedUnsigned<Capacity> },
        { Opcode::I8x16AvgrU, 8, &meaning::averageRounded<Capacity> },
        { Opcode::I16x8AvgrU, 16, &meaning::averageRounded<Capacity> },
        { Opcode::I16x8Q15mulrSatS, 16, &meaning::q15MulRoundSaturated<Capacity> },
    });
    auto const samples = sampleVectors();
    for (auto const& row: rows)
    {
        INFO(isoline::binary::opcodeInfo(row.opcode).text);
        auto const kernel = isoline::numerics::simdBinaryKernel(row.opcode);
        auto const build = [&row](Term lhs, Term rhs) {
            return meaning::lanewise(lhs, rhs, row.laneBits, row.combine);
        };
        for (auto const& lhs: samples)
            for (auto const& rhs: samples)
                CHECK(computed(build, bitsOf(lhs), bitsOf(rhs)) == bitsOf(kernel(lhs, rhs)));
    }
}

TEST_CASE("Meaning.lanesOfUnaryInstructionsAgreeWithNumerics")
{
    auto const rows = std::to_array<UnaryRow>({
        { Opcode::I8x16Neg, 8, &meaning::negate<Capacity> },
        { Opcode::I64x2Neg, 64, &meaning::negate<Capacity> },
        { Opcode::I16x8Abs, 16, &meaning::absolute<Capacity> },
        { Opcode::I32x4Abs, 32, &meaning::absolute<Capacity> },
    });
    for (auto const& row: rows)
    {
        INFO(isoline::binary::opcodeInfo(row.opcode).text);
        auto const build = [&row](Term value, Term /*unused*/) {
            return meaning::lanewise(value, row.laneBits, row.map);
        };
        for (auto const& sample: sampleVectors())
            CHECK(computed(build, bitsOf(sample), bitsOf(sample))
                  == bitsOf(isoline::numerics::simdUnaryKernel(row.opcode)(sample)));
    }
}

TEST_CASE("Meaning.clampedLanesNarrowAsNumericsDoes")
{
    // A narrowing's lanes are the first operand's clamped, then the second's.
    using Clamp = Term (*)(Term, uint8_t);
    struct NarrowRow
    {
        Opcode opcode;    ///< The instruction.
        uint8_t laneBits; ///< The result's lanes' width, half the operands'.
        Clamp clamp;      ///< How a lane is clamped.
    };
    auto const rows = std::to_array<NarrowRow>({
        { Opcode::I8x16NarrowI16x8S, 8, &meaning::clampedSigned<Capacity> },
        { Opcode::I16x8NarrowI32x4S, 16, &meaning::clampedSigned<Capacity> },
        { Opcode::I8x16NarrowI16x8U, 8, &meaning::clampedUnsigned<Capacity> },
        { Opcode::I16x8NarrowI32x4U, 16, &meaning::clampedUnsigned<Capacity> },
    });
    auto const samples = sampleVectors();
    for (auto const& row: rows)
    {
        INFO(isoline::binary::opcodeInfo(row.opcode).text);
        auto const build = [&row](Term lhs, Term rhs) {
            auto const wide = static_cast<uint8_t>(2U * row.laneBits);
            auto const half = 128U / wide;
            return meaning::perLane(128, row.laneBits, [&](unsigned index) {
                return row.clamp(meaning::lane(index < half ? lhs : rhs, index % half, wide), row.laneBits);
            });
        };
        for (auto const& lhs: samples)
            for (auto const& rhs: samples)
                CHECK(computed(build, bitsOf(lhs), bitsOf(rhs))
                      == bitsOf(isoline::numerics::simdBinaryKernel(row.opcode)(lhs, rhs)));
    }
    // A 64-bit value, whose range fills its word.
    auto const toSigned32 = [](Term value, Term /*unused*/) {
        return meaning::clampedSigned(value, 32);
    };
    for (auto const& [value, clamped]: { std::pair { uint64_t { 0x7FFF'FFFF'FFFF'FFFF }, 0x7FFF'FFFFU },
                                         std::pair { uint64_t { 0x8000'0000'0000'0000 }, 0x8000'0000U },
                                         std::pair { ~uint64_t { 4 }, 0xFFFF'FFFBU } })
        CHECK(computed(toSigned32, bitsOf(value, 64), bitsOf(0, 64)) == bitsOf(clamped, 32));
}

TEST_CASE("Meaning.dotPairSumsSaturate")
{
    // The second operand's bytes signed or unsigned: the greatest sum passes an i16's range only signed, the
    // least one is an i16's exactly unsigned.
    auto const signedPair = [](Term lhs, Term rhs) {
        return meaning::dotPairSaturated(lhs, rhs, Extension::Sign);
    };
    auto const mixedPair = [](Term lhs, Term rhs) {
        return meaning::dotPairSaturated(lhs, rhs, Extension::Zero);
    };
    CHECK(computed(signedPair, bitsOf(0x8080, 16), bitsOf(0x8080, 16)) == bitsOf(0x7FFF, 16));
    CHECK(computed(mixedPair, bitsOf(0x8080, 16), bitsOf(0x8080, 16)) == bitsOf(0x8000, 16));
    CHECK(computed(mixedPair, bitsOf(0x8080, 16), bitsOf(0xFFFF, 16)) == bitsOf(0x8000, 16));
    // 3 × 5 + (-2) × 7, and 3 × 5 + (-2) × 254 or × -2.
    CHECK(computed(signedPair, bitsOf(0xFE03, 16), bitsOf(0x0705, 16)) == bitsOf(1, 16));
    CHECK(computed(signedPair, bitsOf(0xFE03, 16), bitsOf(0xFE05, 16)) == bitsOf(19, 16));
    CHECK(computed(mixedPair, bitsOf(0xFE03, 16), bitsOf(0xFE05, 16)) == bitsOf(0xFE13, 16));
}

TEST_CASE("Meaning.laneTestsAgreeWithNumerics")
{
    struct TestRow
    {
        Opcode bitmask;   ///< The instruction gathering the lanes' top bits.
        Opcode allTrue;   ///< The one asking whether every lane is nonzero.
        uint8_t laneBits; ///< Their lanes' width.
    };
    constexpr auto Rows = std::to_array<TestRow>({
        { .bitmask = Opcode::I8x16Bitmask, .allTrue = Opcode::I8x16AllTrue, .laneBits = 8 },
        { .bitmask = Opcode::I16x8Bitmask, .allTrue = Opcode::I16x8AllTrue, .laneBits = 16 },
        { .bitmask = Opcode::I32x4Bitmask, .allTrue = Opcode::I32x4AllTrue, .laneBits = 32 },
        { .bitmask = Opcode::I64x2Bitmask, .allTrue = Opcode::I64x2AllTrue, .laneBits = 64 },
    });
    for (auto const& row: Rows)
        for (auto const& sample: sampleVectors())
        {
            INFO(isoline::binary::opcodeInfo(row.bitmask).text);
            auto const signs = [&row](Term value, Term /*unused*/) {
                return meaning::laneSignBits(value, row.laneBits);
            };
            auto const every = [&row](Term value, Term /*unused*/) {
                return meaning::extended(meaning::everyLaneNonZero(value, row.laneBits), 32, Extension::Zero);
            };
            auto const value = bitsOf(sample);
            CHECK(computed(signs, value, value)
                  == bitsOf(isoline::numerics::simdTestKernel(row.bitmask)(sample).bits, 32));
            CHECK(computed(every, value, value)
                  == bitsOf(isoline::numerics::simdTestKernel(row.allTrue)(sample).bits, 32));
        }
}

TEST_CASE("Meaning.laneShiftCountsAreModuloTheLane")
{
    struct ShiftRow
    {
        Opcode opcode;    ///< The shift.
        uint8_t laneBits; ///< Its lanes' width.
    };
    constexpr auto Rows = std::to_array<ShiftRow>({
        { .opcode = Opcode::I8x16Shl, .laneBits = 8 },
        { .opcode = Opcode::I16x8Shl, .laneBits = 16 },
        { .opcode = Opcode::I32x4Shl, .laneBits = 32 },
        { .opcode = Opcode::I64x2Shl, .laneBits = 64 },
    });
    for (auto const& row: Rows)
        for (auto const count: { 0U, 1U, 7U, 8U, 31U, 33U, 63U, 64U, 0xFFFF'FFFFU })
        {
            INFO(isoline::binary::opcodeInfo(row.opcode).text << " by " << count);
            auto const build = [&row](Term value, Term distance) {
                auto const modulo = meaning::laneShiftCount(distance, row.laneBits);
                return meaning::lanewise(
                    value, row.laneBits, [&](Term lane) { return meaning::shl(lane, modulo); });
            };
            for (auto const& sample: sampleVectors())
                CHECK(computed(build, bitsOf(sample), bitsOf(count, 32))
                      == bitsOf(isoline::numerics::simdShiftKernel(row.opcode)(sample, count)));
        }
}

TEST_CASE("Meaning.byteAtSwizzles")
{
    // A byte index of 16 or more reads 0, as i8x16.swizzle's.
    auto const swizzle = [](Term value, Term indices) {
        return meaning::perLane(
            128, 8, [&](unsigned index) { return meaning::byteAt(value, meaning::lane(indices, index, 8)); });
    };
    auto const samples = sampleVectors();
    for (auto const& value: samples)
        for (auto const& indices: samples)
            CHECK(computed(swizzle, bitsOf(value), bitsOf(indices))
                  == bitsOf(isoline::numerics::simdBinaryKernel(Opcode::I8x16Swizzle)(value, indices)));
}

TEST_CASE("Meaning.extensionsAreAsNamed")
{
    auto const extendedAs = [](Extension extension) {
        return [extension](Term value, Term /*unused*/) {
            return meaning::extended(value, 32, extension);
        };
    };
    CHECK(computed(extendedAs(Extension::Sign), bitsOf(0x80, 8), bitsOf(0, 8)) == bitsOf(0xFFFF'FF80, 32));
    CHECK(computed(extendedAs(Extension::Zero), bitsOf(0x80, 8), bitsOf(0, 8)) == bitsOf(0x80, 32));
}
