// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/numerics/SimdShape.hpp>
#include <isoline/numerics/testing/RelaxedWitnesses.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::Feature;
using isoline::binary::Opcode;
using isoline::binary::OpcodeTable;
using isoline::numerics::evaluateRelaxed;
using isoline::numerics::relaxedChoiceCount;
using isoline::numerics::RelaxedChoicePolicy;
using isoline::numerics::relaxedChoices;
using isoline::numerics::SimdShape;
using isoline::numerics::simdShape;
using isoline::numerics::testing::RelaxedWitnesses;
using isoline::numerics::testing::witnessOf;
using isoline::runtime::V128;

namespace
{

/// How many random operand sets simdKernelsComputeTheDeterministicProfile tries per operator.
constexpr auto OperandSetsPerOpcode = 100'000;

/// Lanes that sit at an edge of some relaxed operator: NaNs, zeros of both signs, infinities, the bounds of
/// the integer conversions, -128 and 0x8000, and indices of 16 and 128; the generator puts one in a lane now
/// and then, whatever the lane's width.
constexpr auto EdgeLanes = std::to_array<uint64_t>({
    0x7FC0'0000,           // f32 NaN
    0xFFC0'0001,           // f32 NaN of another sign and payload
    0x8000'0000,           // f32 -0, i32 minimum
    0x7F80'0000,           // f32 +infinity
    0x4F00'0000,           // f32 2^31
    0x4F80'0000,           // f32 2^32
    0xCF00'0000,           // f32 -2^31
    0xBF00'0000,           // f32 -0.5
    0x7FF8'0000'0000'0000, // f64 NaN
    0xFFF8'0000'0000'0001, // f64 NaN of another sign and payload
    0x8000'0000'0000'0000, // f64 -0
    0x41E0'0000'0000'0000, // f64 2^31
    0x41F0'0000'0000'0000, // f64 2^32
    0x8080'8080'8080'8080, // bytes of -128
    0x8000'8000'8000'8000, // i16 lanes of 0x8000
    0x1010'1010'7F7F'7F7F, // swizzle indices of 16, and 127
    0x0F0F'0F0F'0F0F'0F0F, // a mask of mixed bits
    0,
});

/// A xorshift stream: the operand sets, the same on every host.
class Generator
{
  public:
    [[nodiscard]] uint64_t next() noexcept
    {
        _state ^= _state << 13U;
        _state ^= _state >> 7U;
        _state ^= _state << 17U;
        return _state;
    }

    /// A vector of random words, an edge lane in a word now and then.
    [[nodiscard]] V128 vector() noexcept
    {
        auto vector = V128 {};
        for (auto& word: vector.lanes)
        {
            auto const pick = next();
            word = (pick & 3U) == 0 ? EdgeLanes.at((pick >> 2U) % EdgeLanes.size()) : next();
        }
        return vector;
    }

  private:
    uint64_t _state = 0x2545'F491'4F6C'DD1D;
};

/// The kernel of @p opcode, numerics::simd*Kernel(), on @p operands.
[[nodiscard]] V128 simdKernel(Opcode opcode, std::span<V128 const, 3> operands)
{
    switch (simdShape(opcode))
    {
        case SimdShape::Unary: return isoline::numerics::simdUnaryKernel(opcode)(operands[0]);
        case SimdShape::Binary: return isoline::numerics::simdBinaryKernel(opcode)(operands[0], operands[1]);
        case SimdShape::Ternary:
            return isoline::numerics::simdTernaryKernel(opcode)(operands[0], operands[1], operands[2]);
        default: break;
    }
    FAIL("a relaxed operator is unary, binary or ternary");
    return {};
}

/// The relaxed operators, by OpcodeTable's feature column.
[[nodiscard]] std::vector<Opcode> relaxedOpcodes()
{
    auto opcodes = std::vector<Opcode> {};
    for (auto const& row: OpcodeTable)
        if (row.proposal == Feature::RelaxedSimd)
            opcodes.push_back(row.opcode);
    return opcodes;
}

/// The number of operands @p opcode pops.
[[nodiscard]] std::size_t arityOf(Opcode opcode)
{
    return isoline::binary::signatureInfo(isoline::binary::opcodeInfo(opcode).signature).paramCount;
}

} // namespace

TEST_CASE("RelaxedResults.isRelaxedIsTheRelaxedProposal")
{
    // isRelaxed() holds for exactly the opcodes of the relaxed SIMD proposal (OpcodeTable's), asked of every
    // opcode: the ones before the relaxed range and the ones past it too.
    auto const relaxed = relaxedOpcodes();
    auto past = std::size_t { 0 };
    for (auto const& row: OpcodeTable)
    {
        INFO(isoline::binary::opcodeInfo(row.opcode).text);
        CHECK(isoline::numerics::isRelaxed(row.opcode) == std::ranges::contains(relaxed, row.opcode));
        if (row.opcode > relaxed.back())
            ++past;
    }
    CHECK(past > 0);
}

TEST_CASE("RelaxedResults.everyRelaxedOpcodeHasChoiceZero")
{
    // Every relaxed operator has choice 0, [I]'s and Wasmtime's, and its choices are numbered 0 to count - 1
    // in rows ordered by opcode; no other operator has a row. Each row cites the text.
    auto const opcodes = relaxedOpcodes();
    REQUIRE(opcodes.size() == isoline::numerics::RelaxedOpcodeCount);
    auto choices = std::map<Opcode, std::vector<uint8_t>> {};
    auto previous = std::optional<Opcode> {};
    for (auto const& row: relaxedChoices())
    {
        INFO(isoline::binary::opcodeInfo(row.opcode).text << " choice " << int { row.choice });
        CHECK(isoline::numerics::isRelaxed(row.opcode));
        CHECK_FALSE(row.citation.empty());
        // A choice that is no result of the normative text says so in its citation.
        CHECK((row.parameterValue.has_value() == row.citation.starts_with("[N]")));
        if (previous)
            CHECK(*previous <= row.opcode);
        previous = row.opcode;
        choices[row.opcode].push_back(row.choice);
    }
    for (auto const opcode: opcodes)
    {
        INFO(isoline::binary::opcodeInfo(opcode).text);
        auto const& numbers = choices[opcode];
        REQUIRE_FALSE(numbers.empty());
        CHECK(numbers.front() == 0);
        for (auto const index: std::views::iota(std::size_t { 0 }, numbers.size()))
            CHECK(numbers[index] == index);
        CHECK(relaxedChoiceCount(opcode) == numbers.size());
        // The policy names each of them; wasmtimeDeterministic() is choice 0 throughout.
        CHECK(RelaxedChoicePolicy::wasmtimeDeterministic().choiceOf(opcode) == 0);
        auto const last = static_cast<uint8_t>(numbers.size() - 1);
        CHECK(RelaxedChoicePolicy::wasmtimeDeterministic().with(opcode, last).choiceOf(opcode) == last);
    }
    CHECK(choices.size() == opcodes.size());
    CHECK(relaxedChoiceCount(Opcode::I8x16Swizzle) == 0);
}

TEST_CASE("RelaxedResults.simdKernelsComputeTheDeterministicProfile")
{
    // numerics' kernels (SimdKernels.hpp), which the interpreter executes and the reference falls back on,
    // compute the text's deterministic profile bit for bit, through evaluateRelaxed()'s lookup: each
    // operator its RelaxedChoicePolicy::deterministic() choice, saturating dot products and unfused madd
    // included (#124).
    auto const policy = RelaxedChoicePolicy::deterministic();
    auto generator = Generator {};
    for (auto const opcode: relaxedOpcodes())
    {
        INFO(isoline::binary::opcodeInfo(opcode).text);
        auto mismatches = 0;
        for ([[maybe_unused]] auto const set: std::views::iota(0, OperandSetsPerOpcode))
        {
            auto const operands = std::array { generator.vector(), generator.vector(), generator.vector() };
            auto const popped = std::span<V128 const> { operands }.first(arityOf(opcode));
            if (evaluateRelaxed(opcode, policy.choiceOf(opcode), popped) != simdKernel(opcode, operands))
                ++mismatches;
        }
        CHECK(mismatches == 0);
        // And on its witness, where every two choices differ.
        auto const& witness = RelaxedWitnesses.at(isoline::numerics::relaxedIndexOf(opcode));
        CHECK(evaluateRelaxed(opcode, policy.choiceOf(opcode), witnessOf(opcode))
              == simdKernel(opcode, witness.operands));
    }
}

TEST_CASE("RelaxedResults.choicesDifferWhereTheTextSaysTheyMay")
{
    // Each witness (numerics/testing/RelaxedWitnesses.hpp) holds operands on which the text gives each choice
    // a result of its own: no two choices of an operator compute the same, and every operator has one.
    auto witnessed = std::vector<Opcode> {};
    for (auto const& witness: RelaxedWitnesses)
    {
        INFO(isoline::binary::opcodeInfo(witness.opcode).text);
        witnessed.push_back(witness.opcode);
        auto const operands = std::span<V128 const> { witness.operands }.first(arityOf(witness.opcode));
        auto const count = relaxedChoiceCount(witness.opcode);
        CHECK(count >= 2);
        for (auto const first: std::views::iota(uint8_t { 0 }, count))
            for (auto const second: std::views::iota(static_cast<uint8_t>(first + 1), count))
            {
                INFO("choices " << int { first } << " and " << int { second });
                CHECK(evaluateRelaxed(witness.opcode, first, operands)
                      != evaluateRelaxed(witness.opcode, second, operands));
            }
    }
    CHECK(witnessed == relaxedOpcodes());
}

TEST_CASE("RelaxedResults.deterministicProfileIsTheText")
{
    // The text's deterministic profile (numerics.rst §Relaxed Operations: "every parameter is prescribed to
    // be 0"; profiles.rst §Deterministic Profile), on the four operators where it is not choice 0, each on
    // its witness, against the result the text gives at R = 0, written here from the text, not read from a
    // choice.
    using isoline::numerics::testing::fromLanes32;
    auto const policy = RelaxedChoicePolicy::deterministic();
    struct Row
    {
        Opcode opcode;
        V128 expected;
    };
    auto const rows = std::to_array<Row>({
        // R_fmadd = 0, fadd(fmul(a, b), c): the rounded square less itself, +0 in every lane.
        { .opcode = Opcode::F32x4RelaxedMadd, .expected = V128 {} },
        { .opcode = Opcode::F32x4RelaxedNmadd, .expected = V128 {} },
        { .opcode = Opcode::F64x2RelaxedMadd, .expected = V128 {} },
        { .opcode = Opcode::F64x2RelaxedNmadd, .expected = V128 {} },
        // R_idot = 0, signed, ivdotsat: lane 0's pair -128 * -128 twice saturates to 0x7FFF; lane 1, 1 * -1.
        { .opcode = Opcode::I16x8RelaxedDotI8x16I7x16S, .expected = fromLanes32({ 0xFFFF'7FFF, 0, 0, 0 }) },
        // Lane 0: two pairs saturated to 0x7FFF each, 65534; lane 1, -128 * -1 twice, 256.
        { .opcode = Opcode::I32x4RelaxedDotI8x16I7x16AddS, .expected = fromLanes32({ 65'534, 256, 0, 0 }) },
    });
    for (auto const& row: rows)
    {
        INFO(isoline::binary::opcodeInfo(row.opcode).text);
        CHECK(evaluateRelaxed(row.opcode, policy.choiceOf(row.opcode), witnessOf(row.opcode))
              == row.expected);
    }
    // And every operator's choice is its parameter's R = 0 row, which the four above are not choice 0 of.
    for (auto const opcode: relaxedOpcodes())
    {
        INFO(isoline::binary::opcodeInfo(opcode).text);
        CHECK(isoline::numerics::relaxedChoiceRow(opcode, policy.choiceOf(opcode)).parameterValue == 0);
    }
    CHECK(policy != RelaxedChoicePolicy::wasmtimeDeterministic());
}

TEST_CASE("RelaxedResults.checkNormativeHoldsEachParameterGlobal")
{
    // A production policy computes only results of the normative text, and each of its parameters at one
    // value across every operator that shares it: the text's parameters are global per program.
    using isoline::numerics::checkNormative;
    using isoline::numerics::RelaxedPolicyFault;
    static_assert(checkNormative(RelaxedChoicePolicy::deterministic()).has_value());
    auto const deterministic = RelaxedChoicePolicy::deterministic();
    CHECK(checkNormative(deterministic).has_value());
    // R_laneselect = 1 for i8x16 and 0 for i16x8: one parameter at two values.
    auto const mixed = deterministic.with(Opcode::I8x16RelaxedLaneselect, 1);
    REQUIRE_FALSE(checkNormative(mixed).has_value());
    CHECK(checkNormative(mixed).error().fault == RelaxedPolicyFault::ParameterDisagrees);
    CHECK(checkNormative(mixed).error().opcode == Opcode::I16x8RelaxedLaneselect);
    // Every width at R_laneselect = 1 agrees again.
    auto const blends = mixed.with(Opcode::I16x8RelaxedLaneselect, 1)
                            .with(Opcode::I32x4RelaxedLaneselect, 1)
                            .with(Opcode::I64x2RelaxedLaneselect, 1);
    CHECK(checkNormative(blends).has_value());
    // R_fmadd is madd's and nmadd's: fused f32x4 madd (choice 0, R = 1) beside the unfused rest.
    auto const fusedOnce = deterministic.with(Opcode::F32x4RelaxedMadd, 0);
    REQUIRE_FALSE(checkNormative(fusedOnce).has_value());
    CHECK(checkNormative(fusedOnce).error().fault == RelaxedPolicyFault::ParameterDisagrees);
    // R_idot is both dot products': pmaddubsw's R = 1 for one, R = 0 for the other.
    auto const halfUnsigned = deterministic.with(Opcode::I16x8RelaxedDotI8x16I7x16S, 1);
    REQUIRE_FALSE(checkNormative(halfUnsigned).has_value());
    CHECK(checkNormative(halfUnsigned).error().opcode == Opcode::I32x4RelaxedDotI8x16I7x16AddS);
    CHECK(checkNormative(halfUnsigned.with(Opcode::I32x4RelaxedDotI8x16I7x16AddS, 1)).has_value());
    // No result of the text: the dot products' choice 0, which wasmtimeDeterministic() takes, and vpdpbusd's
    // choice 3.
    auto const kernels = checkNormative(RelaxedChoicePolicy::wasmtimeDeterministic());
    REQUIRE_FALSE(kernels.has_value());
    CHECK(kernels.error().fault == RelaxedPolicyFault::NonNormativeChoice);
    CHECK(kernels.error().opcode == Opcode::I16x8RelaxedDotI8x16I7x16S);
    auto const unsaturated = halfUnsigned.with(Opcode::I32x4RelaxedDotI8x16I7x16AddS, 3);
    REQUIRE_FALSE(checkNormative(unsaturated).has_value());
    CHECK(checkNormative(unsaturated).error().fault == RelaxedPolicyFault::NonNormativeChoice);
    CHECK(checkNormative(unsaturated).error().opcode == Opcode::I32x4RelaxedDotI8x16I7x16AddS);
}

TEST_CASE("RelaxedResults.minMaxChoicesReturnTheOperandsBits")
{
    // Relaxed min and max's choices 1 to 3 give an operand where the text lets them (NAN(n), z1, z2), its
    // bits unchanged, NaN payload and sign included, as minps and maxps return their source operand: never
    // the canonical NaN. Choice 0 is fmin and fmax, whose NaN is canonical.
    using isoline::numerics::testing::fromLanes32;
    using isoline::numerics::testing::fromLanes64;
    constexpr auto NanF32 = uint32_t { 0xFFC0'0001 };      // negative, with a payload
    constexpr auto OtherNanF32 = uint32_t { 0x7FA0'0002 }; // signalling, with another payload
    constexpr auto OneF32 = uint32_t { 0x3F80'0000 };
    constexpr auto NanF64 = uint64_t { 0xFFF8'0000'0000'0001 };
    constexpr auto OneF64 = uint64_t { 0x3FF0'0000'0000'0000 };
    // Lane 0 a NaN first; lane 1 a NaN second; lane 2 both NaNs; lane 3 numbers.
    auto const firstF32 = fromLanes32({ NanF32, OneF32, NanF32, OneF32 });
    auto const secondF32 = fromLanes32({ OneF32, OtherNanF32, OtherNanF32, OneF32 });
    // Choice 1 takes z1, choice 2 z2, choice 3 z2 for a NaN first and z1 for a NaN second.
    auto const pickedF32 = std::to_array<V128>({
        fromLanes32({ NanF32, OneF32, NanF32, OneF32 }),
        fromLanes32({ OneF32, OtherNanF32, OtherNanF32, OneF32 }),
        fromLanes32({ OneF32, OneF32, OtherNanF32, OneF32 }),
    });
    auto const firstF64 = fromLanes64(NanF64, OneF64);
    auto const secondF64 = fromLanes64(OneF64, NanF64);
    auto const pickedF64 = std::to_array<V128>({
        fromLanes64(NanF64, OneF64),
        fromLanes64(OneF64, NanF64),
        fromLanes64(OneF64, OneF64),
    });
    for (auto const opcode: { Opcode::F32x4RelaxedMin, Opcode::F32x4RelaxedMax })
        for (auto const choice: std::views::iota(uint8_t { 1 }, uint8_t { 4 }))
        {
            INFO(isoline::binary::opcodeInfo(opcode).text << " choice " << int { choice });
            auto const operands = std::array { firstF32, secondF32 };
            CHECK(evaluateRelaxed(opcode, choice, operands) == pickedF32.at(choice - 1U));
        }
    for (auto const opcode: { Opcode::F64x2RelaxedMin, Opcode::F64x2RelaxedMax })
        for (auto const choice: std::views::iota(uint8_t { 1 }, uint8_t { 4 }))
        {
            INFO(isoline::binary::opcodeInfo(opcode).text << " choice " << int { choice });
            auto const operands = std::array { firstF64, secondF64 };
            CHECK(evaluateRelaxed(opcode, choice, operands) == pickedF64.at(choice - 1U));
        }
}
