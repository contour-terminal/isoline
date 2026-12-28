// SPDX-License-Identifier: Apache-2.0
// The SIMD operations' meanings (OperationMeaningsSimd.def, #537) held to numerics' kernels
// (numerics/SimdKernels.hpp, SimdLanes.hpp, RelaxedResults.hpp): every integer vector operation on 40 vectors
// and edge-lane vectors, its shifts on every lane width's edge counts, the forms of an immediate on every
// lane and size, and each relaxed production row on the choice it names.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/intermediate/SimdOperations.hpp>
#include <isoline/compiler/intermediate/testing/OperationMeanings.hpp>
#include <isoline/compiler/intermediate/testing/SimdMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/numerics/SimdLanes.hpp>
#include <isoline/numerics/SimdShape.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::compiler::intermediate::ImmediateField;
using isoline::compiler::intermediate::meaningOf;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::OperationMeaning;
using isoline::compiler::intermediate::operationVariableOf;
using isoline::compiler::intermediate::Type;
using isoline::compiler::intermediate::testing::bitsOf;
using isoline::compiler::intermediate::testing::isIntegerVectorOperation;
using isoline::compiler::intermediate::testing::simdTestVectors;
using isoline::compiler::machine::BitVector;
using isoline::compiler::machine::evaluate;
using isoline::numerics::SimdShape;
using isoline::runtime::V128;

namespace
{

using Variables = std::array<BitVector, 64>;

/// The lane width of a splat by its instruction's text.
uint8_t splatLaneBits(std::string_view text)
{
    if (text.starts_with("i8x16"))
        return 8;
    if (text.starts_with("i16x8"))
        return 16;
    return text.starts_with("i32x4") ? 32 : 64;
}

/// What numerics computes for @p opcode, of shape @p shape, on @p operands (and @p count, a shift's, @p
/// scalar, a splat's).
BitVector kernelResultOf(isoline::binary::Opcode opcode,
                         std::span<V128 const, 3> operands,
                         uint32_t count,
                         uint64_t scalar,
                         std::string_view text)
{
    namespace numerics = isoline::numerics;
    switch (numerics::simdShape(opcode))
    {
        case SimdShape::Unary: return bitsOf(numerics::simdUnaryKernel(opcode)(operands[0]));
        case SimdShape::Binary: return bitsOf(numerics::simdBinaryKernel(opcode)(operands[0], operands[1]));
        case SimdShape::Ternary:
            return bitsOf(numerics::simdTernaryKernel(opcode)(operands[0], operands[1], operands[2]));
        case SimdShape::Test:
            return BitVector { .low = numerics::simdTestKernel(opcode)(operands[0]).bits, .width = 32 };
        case SimdShape::Shift: return bitsOf(numerics::simdShiftKernel(opcode)(operands[0], count));
        case SimdShape::Splat:
            switch (splatLaneBits(text))
            {
                case 8: return bitsOf(numerics::splat(static_cast<uint8_t>(scalar)));
                case 16: return bitsOf(numerics::splat(static_cast<uint16_t>(scalar)));
                case 32: return bitsOf(numerics::splat(static_cast<uint32_t>(scalar)));
                default: return bitsOf(numerics::splat(scalar));
            }
        default: break;
    }
    FAIL("no kernel shape for " << text);
    return {};
}

/// @return What @p row's result is on @p variables.
BitVector resultOf(OperationMeaning const& row, Variables const& variables)
{
    return evaluate(row.nodes, *row.result, variables);
}

} // namespace

TEST_CASE("OperationMeanings.everySimdIntegerOperationAgreesWithNumerics")
{
    auto const vectors = simdTestVectors(40, 537);
    auto checked = 0U;
    for (auto const& info: isoline::compiler::intermediate::OperationTable)
    {
        if (!isIntegerVectorOperation(info.operation))
            continue;
        auto const meaning = meaningOf(info.operation);
        CAPTURE(info.text);
        REQUIRE(meaning.has_value());
        CHECK_FALSE(meaning->trapsWhen.has_value());
        auto const opcode = *isoline::compiler::intermediate::generatedFromOf(info.operation);
        auto const shape = isoline::numerics::simdShape(opcode);
        auto variables = Variables {};
        auto failures = 0U;
        for (auto const index: std::views::iota(std::size_t { 0 }, vectors.size()))
        {
            auto const operands = std::array { vectors[index],
                                               vectors[(index + 1) % vectors.size()],
                                               vectors[(index + 7) % vectors.size()] };
            auto const& counts = isoline::compiler::intermediate::testing::SimdShiftCounts;
            auto const count = shape == SimdShape::Shift ? counts[index % counts.size()] : 0U;
            for (auto const operand: std::views::iota(0U, 3U))
                variables[operationVariableOf(operand)] = bitsOf(operands[operand]);
            if (shape == SimdShape::Shift)
                variables[operationVariableOf(1)] =
                    BitVector { .low = 0xDEAD'BEEF'0000'0000U | count, .width = 64 };
            auto const scalar = operands[1].lanes[0];
            if (shape == SimdShape::Splat)
                variables[operationVariableOf(0)] = BitVector { .low = scalar, .width = 64 };
            auto const expected = kernelResultOf(opcode, operands, count, scalar, info.text);
            auto const actual = resultOf(*meaning, variables);
            if (actual != expected && failures++ < 3)
            {
                CAPTURE(index, count, actual.low, actual.high, expected.low, expected.high);
                CHECK(actual == expected);
            }
        }
        CHECK(failures == 0);
        ++checked;
    }
    CHECK(checked > 150);
}

TEST_CASE("OperationMeanings.simdFormsOfAnImmediateAgreeWithNumerics")
{
    namespace numerics = isoline::numerics;
    auto const vectors = simdTestVectors(32, 3537);
    auto variables = Variables {};
    auto state = uint64_t { 37 };

    // v128.const: its two immediates.
    auto const constant = meaningOf(Operation::V128Const);
    REQUIRE(constant.has_value());
    for (auto const& vector: vectors)
    {
        variables[operationVariableOf(ImmediateField::Value)] = bitsOf(vector);
        CHECK(resultOf(*constant, variables) == bitsOf(vector));
    }

    // i8x16.shuffle: random lane indices below 32, and the identity of each operand.
    auto const shuffle = meaningOf(Operation::Shuffle);
    REQUIRE(shuffle.has_value());
    for (auto const index: std::views::iota(std::size_t { 0 }, vectors.size()))
    {
        auto lanes = std::array<std::byte, 16> {};
        for (auto const lane: std::views::iota(0U, 16U))
            lanes[lane] = static_cast<std::byte>(
                index < 2 ? lane + (16U * index)
                          : isoline::compiler::intermediate::testing::splitMix(state) % 32U);
        auto indices = V128 {};
        for (auto const lane: std::views::iota(0U, 16U))
            indices.lanes[lane / 8] |= std::to_integer<uint64_t>(lanes[lane]) << ((lane % 8) * 8U);
        auto const& first = vectors[index];
        auto const& second = vectors[(index + 3) % vectors.size()];
        variables[operationVariableOf(0)] = bitsOf(first);
        variables[operationVariableOf(1)] = bitsOf(second);
        variables[operationVariableOf(ImmediateField::ShuffleLane)] = bitsOf(indices);
        CHECK(resultOf(*shuffle, variables) == bitsOf(numerics::shuffle(first, second, lanes)));
    }

    // extract_lane and replace_lane: every lane of every size, each extension and result type its size takes.
    auto const extract = meaningOf(Operation::ExtractLane);
    auto const replace = meaningOf(Operation::ReplaceLane);
    REQUIRE(extract.has_value());
    REQUIRE(replace.has_value());
    using isoline::binary::Extension;
    struct LaneForm
    {
        uint8_t size;
        Extension extension;
        Type type;
    };
    constexpr auto Forms = std::to_array<LaneForm>({
        { 1, Extension::Sign, Type::I32 },
        { 1, Extension::Zero, Type::I32 },
        { 2, Extension::Sign, Type::I32 },
        { 2, Extension::Zero, Type::I32 },
        { 4, Extension::Zero, Type::I32 },
        { 4, Extension::Zero, Type::F32 },
        { 8, Extension::Zero, Type::I64 },
        { 8, Extension::Zero, Type::F64 },
    });
    for (auto const& vector: vectors)
    {
        auto const scalar = isoline::compiler::intermediate::testing::splitMix(state);
        for (auto const& form: Forms)
        {
            for (auto const lane: std::views::iota(0U, 16U / form.size))
            {
                variables[operationVariableOf(0)] = bitsOf(vector);
                variables[operationVariableOf(1)] = BitVector { .low = scalar, .width = 64 };
                variables[operationVariableOf(ImmediateField::Lane)] = BitVector { .low = lane, .width = 8 };
                variables[operationVariableOf(ImmediateField::Size)] =
                    BitVector { .low = form.size, .width = 8 };
                variables[operationVariableOf(ImmediateField::Extension)] =
                    BitVector { .low = std::to_underlying(form.extension), .width = 8 };
                variables[operationVariableOf(ImmediateField::Type)] =
                    BitVector { .low = std::to_underlying(form.type), .width = 8 };
                auto const bits = form.size * 8U;
                auto const laneMask = bits == 64 ? ~uint64_t { 0 } : (uint64_t { 1 } << bits) - 1U;
                auto const shift = (lane * bits) % 64U;
                auto const raw = (vector.lanes[(lane * bits) / 64U] >> shift) & laneMask;
                auto expected = raw;
                if (form.extension == Extension::Sign && (raw >> (bits - 1U)) != 0)
                    expected |= ~laneMask;
                if (form.type == Type::I32 || form.type == Type::F32)
                    expected &= 0xFFFF'FFFF;
                CAPTURE(form.size, lane, std::to_underlying(form.extension), std::to_underlying(form.type));
                CHECK(resultOf(*extract, variables) == BitVector { .low = expected, .width = 64 });
                auto replaced = vector;
                replaced.lanes[(lane * bits) / 64U] =
                    (replaced.lanes[(lane * bits) / 64U] & ~(laneMask << shift))
                    | ((scalar & laneMask) << shift);
                CHECK(resultOf(*replace, variables) == bitsOf(replaced));
            }
        }
    }
}

TEST_CASE("OperationMeanings.relaxedIntegerChoicesAgreeWithRelaxedResults")
{
    // Each relaxed row computes the choice it names (numerics::evaluateRelaxed()), on the production
    // operation of its operator; the operator's deterministic row the text's deterministic profile.
    using isoline::compiler::intermediate::RelaxedOperationMeaningTable;
    using isoline::compiler::intermediate::testing::relaxedOpcodeOfProduction;
    auto const vectors = simdTestVectors(40, 5370);
    auto variables = Variables {};
    auto rows = 0U;
    for (auto const& row: RelaxedOperationMeaningTable)
    {
        // A relaxed float operator's rows are OperationMeanings.everyRelaxedFloatChoiceAgreesWithNumerics'
        // (#538), a relaxed truncation's ...everyRelaxedTruncationChoiceAgreesWithNumerics'.
        auto const name = isoline::compiler::intermediate::nameOf(row.meaning.operation);
        if (name.starts_with("f32") || name.starts_with("f64") || name.contains("relaxed_trunc"))
            continue;
        auto const opcode = relaxedOpcodeOfProduction(row.meaning.operation);
        CAPTURE(name, row.choice);
        REQUIRE(opcode.has_value());
        CHECK_FALSE(meaningOf(row.meaning.operation).has_value());
        for (auto const index: std::views::iota(std::size_t { 0 }, vectors.size()))
        {
            auto const operands = std::array { vectors[index],
                                               vectors[(index + 1) % vectors.size()],
                                               vectors[(index + 5) % vectors.size()] };
            for (auto const operand: std::views::iota(0U, 3U))
                variables[operationVariableOf(operand)] = bitsOf(operands[operand]);
            auto const arity = isoline::numerics::simdShape(*opcode) == SimdShape::Ternary ? 3U : 2U;
            auto const expected =
                isoline::numerics::evaluateRelaxed(*opcode, row.choice, std::span(operands).first(arity));
            CAPTURE(index);
            CHECK(evaluate(row.meaning.nodes, *row.meaning.result, variables) == bitsOf(expected));
        }
        ++rows;
    }
    CHECK(rows == 16);
}

TEST_CASE("OperationMeanings.everySimdIntegerOperationHasAMeaning")
{
    using isoline::compiler::intermediate::relaxedMeaningOf;
    auto count = 0U;
    for (auto const& info: isoline::compiler::intermediate::OperationTable)
    {
        if (!isIntegerVectorOperation(info.operation))
            continue;
        CAPTURE(info.text);
        CHECK(meaningOf(info.operation).has_value());
        ++count;
    }
    // 144 integer lane, bitwise and swizzle operations, and the relaxed integer operators' 8 deterministic
    // rows.
    CHECK(count == 152);
    for (auto const operation: isoline::compiler::intermediate::testing::ImmediateVectorOperations)
        CHECK(meaningOf(operation).has_value());
    // Every choice either target takes of a relaxed integer operator (x86_64/RelaxedChoices.hpp,
    // arm64/RelaxedChoices.hpp; their tests hold each production row to it).
    for (auto const& [operation, choices]: std::to_array<std::pair<Operation, std::array<uint8_t, 2>>>({
             { Operation::I8x16RelaxedSwizzleProduction, { 0, 1 } },
             { Operation::I8x16RelaxedLaneselectProduction, { 0, 1 } },
             { Operation::I16x8RelaxedLaneselectProduction, { 0, 1 } },
             { Operation::I32x4RelaxedLaneselectProduction, { 0, 1 } },
             { Operation::I64x2RelaxedLaneselectProduction, { 0, 1 } },
             { Operation::I16x8RelaxedQ15mulrSProduction, { 0, 1 } },
             { Operation::I16x8RelaxedDotI8x16I7x16SProduction, { 1, 2 } },
             { Operation::I32x4RelaxedDotI8x16I7x16AddSProduction, { 1, 2 } },
         }))
        for (auto const choice: choices)
            CHECK(relaxedMeaningOf(operation, choice).has_value());
}
