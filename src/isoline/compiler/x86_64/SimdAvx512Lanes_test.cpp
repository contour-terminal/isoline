// SPDX-License-Identifier: Apache-2.0
// x86-64's AVX-512 rows of P5b Task 23b's second part (Decision D23) and GFNI's byte shifts (D29):
// i64x2.shr_s by vpsraq (a count in a register and a constant one), the splats of a General register,
// i16x8.bitmask and all_true through k1, i8x16.shuffle's vpermi2b, the relaxed unsigned truncations'
// 0xFFFFFFFF choice and the VNNI dot product. Each selected where its features are and never below, of D23's
// length; the counts, the matrices and the relaxed choices checked against the numerics kernels by the
// instructions' documented rules without a host that runs them; and the constant shifts executed where the
// host runs their features (D27: a feature set the host lacks is skipped with what it misses named).

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/RelaxedChoices.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/ShufflePatterns.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/compiler/x86_64/testing/SimdLowering.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/SimdCases.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::binary::Opcode;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::x86_64::ByteShift;
using isoline::compiler::x86_64::Mnemonic;
using isoline::compiler::x86_64::SelectionRow;
using isoline::compiler::x86_64::SelectionRowId;
using isoline::compiler::x86_64::SelectionTable;
using isoline::compiler::x86_64::SequenceOperand;
using isoline::compiler::x86_64::SequenceSlot;
using isoline::compiler::x86_64::SequenceStep;
using isoline::compiler::x86_64::SequenceStepKind;
using isoline::compiler::x86_64::SimdTierRow;
using isoline::compiler::x86_64::SimdTierTable;
using isoline::compiler::x86_64::VectorSequence;
using isoline::compiler::x86_64::testing::compileSimd;
using isoline::compiler::x86_64::testing::instantiateSimd;
using isoline::compiler::x86_64::testing::namesOf;
using isoline::compiler::x86_64::testing::selectOf;
using isoline::compiler::x86_64::testing::simdSelection;
using isoline::execution::testing::configFor;
using isoline::execution::testing::hostRuns;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::simd::show;
using isoline::execution::testing::simd::vectorsOfEdges;
using isoline::runtime::ExecutionMode;
using isoline::runtime::V128;
using isoline::runtime::Value;

namespace
{

/// The SimdTierTable row named @p name.
[[nodiscard]] SimdTierRow const& tierNamed(std::string_view name)
{
    auto const tier = std::ranges::find(SimdTierTable, name, &SimdTierRow::name);
    REQUIRE(tier != SimdTierTable.end());
    return *tier;
}

/// The features a test selects or runs at: every SimdTierTable row, and each with GFNI, which no tier holds
/// (D29: its rows are selected beside the tiers).
[[nodiscard]] std::vector<std::pair<std::string, CpuFeatures>> featureSets()
{
    auto sets = std::vector<std::pair<std::string, CpuFeatures>> {};
    for (auto const& tier: SimdTierTable)
    {
        sets.emplace_back(std::string { tier.name }, tier.features);
        sets.emplace_back(std::format("{} with GFNI", tier.name), tier.features.with(CpuFeature::Gfni));
    }
    return sets;
}

/// The row named @p row.
[[nodiscard]] SelectionRow const& rowOf(SelectionRowId row)
{
    return SelectionTable[std::to_underlying(row)];
}

/// The sequence row @p row emits.
[[nodiscard]] isoline::compiler::x86_64::VectorSequenceRow const& sequenceOf(SelectionRowId row)
{
    auto const& selection = rowOf(row);
    REQUIRE(selection.emitter.kind == isoline::compiler::x86_64::EmitterKind::VectorSequence);
    return isoline::compiler::x86_64::vectorSequenceRow(
        static_cast<VectorSequence>(selection.emitter.parameter));
}

/// The steps of @p row's sequence.
[[nodiscard]] std::span<SequenceStep const> stepsOf(SelectionRowId row)
{
    auto const& sequence = sequenceOf(row);
    return std::span { sequence.steps.data(), sequence.count };
}

/// The step of @p row's sequence whose form is @p form.
[[nodiscard]] SequenceStep const& stepOf(SelectionRowId row, Mnemonic form)
{
    auto const steps = stepsOf(row);
    auto const found = std::ranges::find_if(steps, [&](SequenceStep const& step) {
        return step.kind == SequenceStepKind::Instruction && step.form == form;
    });
    REQUIRE(found != steps.end());
    return *found;
}

/// The binary of @p wat.
[[nodiscard]] std::vector<std::byte> bytesOf(std::string_view wat)
{
    auto bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// A module of one function of the parameters every row's operands come from (three vectors, an i32, an i64)
/// returning @p result, of body @p body.
[[nodiscard]] std::string functionText(std::string_view body, std::string_view result)
{
    return std::format("(module (func (param v128 v128 v128 i32 i64) (result {}) {}))", result, body);
}

/// The copies a sequence's two-address steps take, which the register allocator coalesces, and the zero
/// idiom: what D23 does not count.
constexpr auto Copies = std::to_array<std::string_view>({ "MovapsRR", "VmovapsRR", "VxorpsRRR", "Mov64RR" });

/// The instructions @p names emitted, copies left out (Copies), and only instructions: what D23 counts (a
/// pool constant's load is a pseudo-instruction, which D23 leaves out too).
[[nodiscard]] std::size_t lengthOf(std::vector<std::string_view> const& names)
{
    auto const isInstruction = [](std::string_view name) {
        return std::ranges::any_of(isoline::compiler::x86_64::EncodingTable,
                                   [&](auto const& row) { return row.name == name; });
    };
    return static_cast<std::size_t>(std::ranges::count_if(names, [&](std::string_view name) {
        return isInstruction(name) && !std::ranges::contains(Copies, name);
    }));
}

/// The names function 0 of @p bytes selects at @p features in Production mode, and the selection's
/// statistics.
[[nodiscard]] auto selectionAt(std::vector<std::byte> const& bytes, CpuFeatures features)
{
    auto options = simdSelection(features);
    options.translation.mode = ExecutionMode::Production;
    return selectOf(bytes, options);
}

/// One row of this task: the function's body and result, its row, the instructions it emits (D23's
/// "After"; copies, the zero idiom and pool loads left out, as D23 leaves constant loads out).
struct LaneRow
{
    std::string_view body;   ///< The function's body, of the parameters functionText() gives.
    std::string_view result; ///< Its result type.
    SelectionRowId row;      ///< The row it selects where the features are.
    std::size_t length;      ///< What the row emits.
};

/// The rows of this task. i64x2.shr_s's count in a register is 1 + its setup (and 63, movd): D23's "1 + count
/// setup". all_true moves k1 out and computes (m - 1) >> 31, as the SSE rows do from pmovmskb's mask, in
/// place of D23's kortest, setz and movzx: 4 either way, and no flags held across steps. The relaxed dot
/// product is pmaddubsw and vpdpwssd, not D23's vpdpbusd (its amendment: the pair sums saturate).
constexpr auto LaneRows = std::to_array<LaneRow>({
    { "(i64x2.shr_s (local.get 0) (local.get 3))", "v128", SelectionRowId::I64x2ShrSAvx512, 3 },
    { "(i64x2.shr_s (local.get 0) (i32.const 65))", "v128", SelectionRowId::I64x2ShrSImmediateAvx512, 1 },
    { "(i8x16.splat (local.get 3))", "v128", SelectionRowId::I8x16SplatAvx512, 1 },
    { "(i16x8.splat (local.get 3))", "v128", SelectionRowId::I16x8SplatAvx512, 1 },
    { "(i32x4.splat (local.get 3))", "v128", SelectionRowId::I32x4SplatAvx512, 1 },
    { "(i64x2.splat (local.get 4))", "v128", SelectionRowId::I64x2SplatAvx512, 1 },
    { "(i16x8.bitmask (local.get 0))", "i32", SelectionRowId::I16x8BitmaskAvx512, 2 },
    { "(i8x16.all_true (local.get 0))", "i32", SelectionRowId::I8x16AllTrueAvx512, 4 },
    { "(i16x8.all_true (local.get 0))", "i32", SelectionRowId::I16x8AllTrueAvx512, 4 },
    { "(i32x4.all_true (local.get 0))", "i32", SelectionRowId::I32x4AllTrueAvx512, 4 },
    { "(i64x2.all_true (local.get 0))", "i32", SelectionRowId::I64x2AllTrueAvx512, 4 },
    { "(i32x4.relaxed_trunc_f32x4_u (local.get 0))",
      "v128",
      SelectionRowId::I32x4RelaxedTruncF32x4UProductionAvx512,
      1 },
    { "(i32x4.relaxed_trunc_f64x2_u_zero (local.get 0))",
      "v128",
      SelectionRowId::I32x4RelaxedTruncF64x2UZeroProductionAvx512,
      1 },
    { "(i32x4.relaxed_dot_i8x16_i7x16_add_s (local.get 0) (local.get 1) (local.get 2))",
      "v128",
      SelectionRowId::I32x4RelaxedDotI8x16I7x16AddSProductionAvx512Vnni,
      2 },
    { "(i8x16.shl (local.get 0) (i32.const 11))", "v128", SelectionRowId::I8x16ShlGfni, 1 },
    { "(i8x16.shr_s (local.get 0) (i32.const 3))", "v128", SelectionRowId::I8x16ShrSGfni, 1 },
    { "(i8x16.shr_u (local.get 0) (i32.const 7))", "v128", SelectionRowId::I8x16ShrUGfni, 1 },
});

/// A two-operand shuffle no cheaper ShufflePatternTable row computes: TableTwo's below VBMI, vpermi2b's with
/// it.
constexpr auto PermutedShuffle = std::string_view {
    "(i8x16.shuffle 3 25 1 30 16 0 7 28 5 18 11 22 31 4 8 13 (local.get 0) (local.get 1))"
};

/// vpsraq of a 64-bit lane @p lane by @p count, as the instruction computes it (Intel SDM, VPSRAQ): a count
/// past 63 fills the lane with its sign.
[[nodiscard]] constexpr uint64_t shiftRightArithmetic(uint64_t lane, uint64_t count) noexcept
{
    // The logical shift, its vacated high bits filled with the sign: a count past 63 shifts by 63, the sign
    // in every bit.
    auto const shift = std::min(count, uint64_t { 63 });
    auto const signs = uint64_t { 0 } - (lane >> 63U);
    return (lane >> shift) | (signs & ~(~uint64_t { 0 } >> shift));
}

/// gf2p8affineqb of byte @p byte by the matrix @p matrix and immediate @p immediate (Intel SDM,
/// GF2P8AFFINEQB): bit i of the result the parity of the matrix's byte 7 − i and the byte, then xor the
/// immediate's bit i.
[[nodiscard]] constexpr uint8_t affineOf(uint64_t matrix, uint8_t byte, uint8_t immediate) noexcept
{
    auto result = 0U;
    for (auto const bit: std::views::iota(0U, 8U))
    {
        auto const row = static_cast<unsigned>(matrix >> (8U * (7U - bit))) & 0xFFU;
        auto const parity = static_cast<unsigned>(std::popcount(row & unsigned { byte })) & 1U;
        result |= (parity ^ ((unsigned { immediate } >> bit) & 1U)) << bit;
    }
    return static_cast<uint8_t>(result);
}

/// Byte @p index of @p vector.
[[nodiscard]] constexpr uint8_t byteOf(V128 vector, std::size_t index) noexcept
{
    return static_cast<uint8_t>(vector.lanes[index / 8] >> (8U * (index % 8)));
}

/// @p vector with byte @p index @p byte.
[[nodiscard]] constexpr V128 withByte(V128 vector, std::size_t index, uint8_t byte) noexcept
{
    auto const shift = 8U * (index % 8);
    vector.lanes[index / 8] =
        (vector.lanes[index / 8] & ~(uint64_t { 0xFF } << shift)) | (uint64_t { byte } << shift);
    return vector;
}

/// Every byte value, sixteen to a vector: the vectors a byte shift is checked on.
[[nodiscard]] std::vector<V128> everyByte()
{
    auto vectors = std::vector<V128> {};
    for (auto const first: std::views::iota(0U, 16U))
    {
        auto vector = V128 {};
        for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
            vector = withByte(vector, index, static_cast<uint8_t>((std::size_t { first } * 16U) + index));
        vectors.push_back(vector);
    }
    return vectors;
}

/// The features of @p features the host lacks, by name; none where it runs them.
[[nodiscard]] std::string missingOf(CpuFeatures features)
{
    auto const host = isoline::execution::HostCpuFeatureProbe {}.features();
    return isoline::compiler::x86_64::namesOf(features.without(host));
}

} // namespace

TEST_CASE("X86_64Simd.avx512LaneRowsAreSelected")
{
    // Each row is its operation's at every feature set that has its features, and emits D23's "After" there;
    // at every other one it is not selected (its operation's AVX2 or lower row is).
    for (auto const& laneRow: LaneRows)
    {
        INFO(laneRow.body);
        auto const bytes = bytesOf(functionText(laneRow.body, laneRow.result));
        auto const frame = bytesOf(
            functionText(laneRow.result == "i32" ? "(local.get 3)" : "(local.get 0)", laneRow.result));
        auto selectedSomewhere = false;
        for (auto const& [name, features]: featureSets())
        {
            INFO("at " << name);
            auto const selected = selectionAt(bytes, features);
            auto const required = features.containsAll(rowOf(laneRow.row).requirement);
            CHECK((selected->statistics.hitsOf(laneRow.row) == 1) == required);
            if (!required)
                continue;
            selectedSomewhere = true;
            auto const framed = lengthOf(namesOf(*selectionAt(frame, features)->function));
            CHECK(lengthOf(namesOf(*selected->function)) == framed + laneRow.length);
        }
        CHECK(selectedSomewhere);
    }
}

TEST_CASE("X86_64Simd.avx512PermutesTwoSourceShuffles")
{
    // i8x16.shuffle of two live sources that no cheaper pattern computes is vpermi2b where VBMI is (one pool
    // constant of indices), and TableTwo's two pshufb and por below it.
    auto const bytes = bytesOf(functionText(PermutedShuffle, "v128"));
    for (auto const& tier: SimdTierTable)
    {
        INFO(tier.name);
        auto const names = namesOf(*selectionAt(bytes, tier.features)->function);
        auto const hasVbmi =
            tier.features.containsAll(isoline::compiler::x86_64::shuffleRequirements::Avx512Vbmi);
        CHECK(std::ranges::contains(names, std::string_view { "Vpermi2bRRR" }) == hasVbmi);
        if (hasVbmi)
            CHECK(std::ranges::count(names, std::string_view { "VpshufbRRR" }) == 0);
    }
    // vpermi2b's indices are the shuffle's own, bit 4 the second operand's: checked by its rule.
    auto const lanes =
        isoline::compiler::x86_64::ShuffleLanes { 3, 25, 1, 30, 16, 0, 7, 28, 5, 18, 11, 22, 31, 4, 8, 13 };
    auto const match = isoline::compiler::x86_64::selectShuffle(lanes, tierNamed("AVX-512 full").features);
    CHECK(match.pattern == isoline::compiler::x86_64::ShufflePattern::PermuteTwo);
    auto const indices = isoline::compiler::x86_64::permuteIndicesOf(lanes);
    for (auto const a: vectorsOfEdges())
    {
        auto const b = V128 { .lanes = { ~a.lanes[1], a.lanes[0] ^ uint64_t { 0x0123'4567'89AB'CDEF } } };
        auto permuted = V128 {};
        for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
        {
            auto const selector = static_cast<uint8_t>(indices[index / 8] >> (8U * (index % 8)));
            auto const source = (selector & 0x10U) != 0 ? b : a;
            permuted = withByte(permuted, index, byteOf(source, selector & 0x0FU));
        }
        auto expected = V128 {};
        for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
            expected = withByte(expected, index, byteOf(lanes[index] < 16 ? a : b, lanes[index] % 16U));
        CHECK(show(permuted) == show(expected));
    }
}

TEST_CASE("X86_64Simd.avx512ShiftRightSignedQuadwordsCount")
{
    // Without an AVX-512 host: the count vpsraq is given, read from VectorSequences.def (the constant
    // count's immediate mask, the register count's and), under vpsraq's documented rule, equals
    // i64x2.shr_s's kernel for every count from 0 past 128, on vectors of edges. A mask of 31 fails it at
    // counts 32 to 63.
    auto const immediate = stepOf(SelectionRowId::I64x2ShrSImmediateAvx512, Mnemonic::VpsraqRRI);
    REQUIRE(immediate.operands[2].slot == SequenceSlot::Count);
    auto const immediateMask = static_cast<uint64_t>(immediate.operands[2].value);
    auto const masked = stepOf(SelectionRowId::I64x2ShrSAvx512, Mnemonic::And32RI8);
    REQUIRE(masked.operands[1].slot == SequenceSlot::Operand1);
    REQUIRE(masked.operands[2].slot == SequenceSlot::Immediate);
    auto const registerMask = static_cast<uint64_t>(masked.operands[2].value);
    auto const kernel = isoline::numerics::simdShiftKernel(Opcode::I64x2ShrS);
    for (auto const count: std::views::iota(uint32_t { 0 }, uint32_t { 140 }))
        for (auto const mask: { immediateMask, registerMask })
            for (auto const vector: vectorsOfEdges())
            {
                INFO(std::format("count {}, mask {:#x}", count, mask));
                auto const shifted =
                    V128 { .lanes = { shiftRightArithmetic(vector.lanes[0], count & mask),
                                      shiftRightArithmetic(vector.lanes[1], count & mask) } };
                CHECK(show(shifted) == show(kernel(vector, count)));
            }
}

TEST_CASE("X86_64Simd.gfniByteShifts")
{
    // D29 without a GFNI host: each byte shift's row names the matrix of its own shift (VectorSequences.def)
    // and gf2p8affineqb's immediate; that matrix at every count from 0 to 15 (taken modulo 8, as the emitter
    // does) and past, under gf2p8affineqb's documented rule, equals the shift's kernel on every byte value.
    // A wrong matrix (count 7's, say) fails it.
    struct Shift
    {
        Opcode opcode;
        SelectionRowId row;
        ByteShift shift;
    };
    for (auto const& shift: std::to_array<Shift>({
             { Opcode::I8x16Shl, SelectionRowId::I8x16ShlGfni, ByteShift::Left },
             { Opcode::I8x16ShrS, SelectionRowId::I8x16ShrSGfni, ByteShift::RightSigned },
             { Opcode::I8x16ShrU, SelectionRowId::I8x16ShrUGfni, ByteShift::RightUnsigned },
         }))
    {
        INFO(isoline::binary::opcodeInfo(shift.opcode).text);
        auto const steps = stepsOf(shift.row);
        REQUIRE(steps.size() == 2);
        REQUIRE(steps[0].kind == SequenceStepKind::ShiftMatrix);
        CHECK(static_cast<ByteShift>(steps[0].constant) == shift.shift);
        auto const& affine = stepOf(shift.row, Mnemonic::Vgf2p8affineqbRRRI);
        REQUIRE(affine.operands[1].slot == SequenceSlot::Operand0);
        REQUIRE(affine.operands[2].slot == steps[0].operands[0].slot);
        auto const immediate = static_cast<uint8_t>(affine.operands[3].value);
        auto const kernel = isoline::numerics::simdShiftKernel(shift.opcode);
        for (auto const count:
             { 0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U, 13U, 14U, 15U, 31U, 255U })
        {
            INFO("count " << count);
            auto const matrix = isoline::compiler::x86_64::byteShiftMatrixOf(
                static_cast<ByteShift>(steps[0].constant), count);
            for (auto const vector: everyByte())
            {
                auto shifted = V128 {};
                for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
                    shifted = withByte(shifted, index, affineOf(matrix, byteOf(vector, index), immediate));
                CHECK(show(shifted) == show(kernel(vector, count)));
            }
        }
    }
}

TEST_CASE("X86_64Simd.constantShiftsMatchTheKernels")
{
    // The shifts by a constant count, executed: i64x2.shr_s's vpsraq immediate at the AVX-512 tiers, the GFNI
    // byte shifts at every tier with GFNI and AVX, each count from 0 to 15 and past, on vectors of edges,
    // against the kernels. A feature set the host lacks is skipped with what it misses named; a host that
    // runs no x86-64 code compiles them all and runs none.
    auto text = std::string { "(module" };
    struct Function
    {
        Opcode opcode;
        uint32_t count;
    };
    auto functions = std::vector<Function> {};
    for (auto const opcode: { Opcode::I8x16Shl, Opcode::I8x16ShrS, Opcode::I8x16ShrU, Opcode::I64x2ShrS })
        for (auto const count: { 0U, 1U, 3U, 7U, 8U, 9U, 15U, 31U, 63U, 64U, 65U, 127U })
        {
            functions.push_back(Function { .opcode = opcode, .count = count });
            text += std::format(" (func (param v128) (result v128) ({} (local.get 0) (i32.const {})))",
                                isoline::binary::opcodeInfo(opcode).text,
                                count);
        }
    text += ')';
    auto const module = moduleOf(text);
    auto skipped = std::vector<std::string> {};
    auto executed = 0U;
    for (auto const& [name, features]: featureSets())
    {
        if (!features.contains(CpuFeature::Avx512F)
            && !features.containsAll(isoline::compiler::x86_64::requirements::AvxGfni))
            continue;
        INFO("at " << name);
        auto const config = configFor(Architecture::X64, ExecutionMode::Production, features);
        if (!hostRuns(Architecture::X64))
        {
            CHECK(compileSimd(*module, config).has_value());
            continue;
        }
        if (auto const missing = missingOf(features); !missing.empty())
        {
            skipped.push_back(std::format("{} (no {})", name, missing));
            continue;
        }
        auto instance = instantiateSimd(module, config);
        REQUIRE(instance.has_value());
        for (auto const [codeIndex, function]: core::views::enumerate(functions))
        {
            INFO(isoline::binary::opcodeInfo(function.opcode).text << " by " << function.count);
            for (auto const vector: vectorsOfEdges())
            {
                auto const result =
                    (*instance)->call(static_cast<uint32_t>(codeIndex), std::vector<Value> { vector });
                REQUIRE(result.has_value());
                CHECK(show(std::get<V128>(result->front()))
                      == show(isoline::numerics::simdShiftKernel(function.opcode)(vector, function.count)));
            }
        }
        ++executed;
    }
    if (!hostRuns(Architecture::X64))
        SKIP("the code is x86-64's: every feature set compiled, none run");
    for (auto const& set: skipped)
        WARN("skipped: " << set);
    if (executed == 0)
        SKIP("the host runs no AVX-512 or GFNI feature set");
}

TEST_CASE("X86_64Relaxed.avx512RowsRecordTheirChoice")
{
    // The AVX-512 production rows of relaxed_trunc_f32x4_u and relaxed_trunc_f64x2_u_zero record choice 1
    // (0xFFFFFFFF for NaN and out of range, R_trunc_u = 1) and the VNNI row of relaxed_dot_i8x16_i7x16_add_s
    // choice 1 (signed by unsigned, pair sums saturated: never vpdpbusd's choice 3, D23's amendment); each is
    // the production row its features select, and what its instructions compute by their documented rules
    // is evaluateRelaxed() of that choice. Executed, productionRowsMatchTheirChoice holds them at every tier.
    using isoline::compiler::x86_64::productionRowOf;
    using isoline::compiler::x86_64::x64RelaxedChoiceOf;
    auto const avx2 = tierNamed("AVX2").features;
    auto const avx512 = tierNamed("AVX-512").features;
    auto const full = tierNamed("AVX-512 full").features;
    CHECK(productionRowOf(Opcode::I32x4RelaxedTruncF32x4U, avx512).row
          == SelectionRowId::I32x4RelaxedTruncF32x4UProductionAvx512);
    CHECK(productionRowOf(Opcode::I32x4RelaxedTruncF64x2UZero, avx512).row
          == SelectionRowId::I32x4RelaxedTruncF64x2UZeroProductionAvx512);
    CHECK(productionRowOf(Opcode::I32x4RelaxedDotI8x16I7x16AddS, full).row
          == SelectionRowId::I32x4RelaxedDotI8x16I7x16AddSProductionAvx512Vnni);
    CHECK(productionRowOf(Opcode::I32x4RelaxedDotI8x16I7x16AddS, avx512).row
          != SelectionRowId::I32x4RelaxedDotI8x16I7x16AddSProductionAvx512Vnni);
    for (auto const opcode: { Opcode::I32x4RelaxedTruncF32x4U, Opcode::I32x4RelaxedTruncF64x2UZero })
    {
        CHECK(x64RelaxedChoiceOf(opcode, avx2) == 0);
        CHECK(x64RelaxedChoiceOf(opcode, avx512) == 1);
        CHECK(x64RelaxedChoiceOf(opcode, full) == 1);
    }
    CHECK(x64RelaxedChoiceOf(Opcode::I32x4RelaxedDotI8x16I7x16AddS, full) == 1);
    CHECK(isoline::numerics::checkNormative(isoline::compiler::x86_64::x64RelaxedPolicy(full)).has_value());
    // AVX-VNNI's row, the VEX vpdpwssd, where AVX-VNNI is and AVX-512 VNNI is not: its ones are a pool load,
    // which EVEX's broadcast spares, so AVX-512 VNNI's row comes first (3 instructions to 2). Choice 1 as
    // well.
    for (auto const features: { avx2, avx512, full })
    {
        auto const withVnni = features.with(CpuFeature::AvxVnni);
        CHECK(productionRowOf(Opcode::I32x4RelaxedDotI8x16I7x16AddS, withVnni).row
              == (features == full ? SelectionRowId::I32x4RelaxedDotI8x16I7x16AddSProductionAvx512Vnni
                                   : SelectionRowId::I32x4RelaxedDotI8x16I7x16AddSProductionAvxVnni));
        CHECK(productionRowOf(Opcode::I32x4RelaxedDotI8x16I7x16AddS, features).row
              != SelectionRowId::I32x4RelaxedDotI8x16I7x16AddSProductionAvxVnni);
        CHECK(x64RelaxedChoiceOf(Opcode::I32x4RelaxedDotI8x16I7x16AddS, withVnni) == 1);
        CHECK(isoline::numerics::checkNormative(isoline::compiler::x86_64::x64RelaxedPolicy(withVnni))
                  .has_value());
    }

    SECTION("vcvttps2udq and vcvttpd2udq compute choice 1")
    {
        // Each row is the one conversion: NaN, a lane at or below -1 and one at or past 2^32 give 0xFFFFFFFF.
        auto const truncate = [](double value) -> uint32_t {
            if (std::isnan(value) || value <= -1.0 || value >= 4294967296.0)
                return std::numeric_limits<uint32_t>::max();
            return static_cast<uint32_t>(std::trunc(value));
        };
        struct Conversion
        {
            Opcode opcode;
            SelectionRowId row;
            Mnemonic form;
        };
        for (auto const& conversion: std::to_array<Conversion>({
                 { Opcode::I32x4RelaxedTruncF32x4U,
                   SelectionRowId::I32x4RelaxedTruncF32x4UProductionAvx512,
                   Mnemonic::Vcvttps2udqRR },
                 { Opcode::I32x4RelaxedTruncF64x2UZero,
                   SelectionRowId::I32x4RelaxedTruncF64x2UZeroProductionAvx512,
                   Mnemonic::Vcvttpd2udqRR },
             }))
        {
            auto const steps = stepsOf(conversion.row);
            REQUIRE(steps.size() == 1);
            CHECK(steps[0].form == conversion.form);
            auto const isDouble = conversion.form == Mnemonic::Vcvttpd2udqRR;
            auto const corners = std::to_array<uint64_t>({ 0x0000'0000'0000'0000,
                                                           0x8000'0000'0000'0000,
                                                           0x7FF8'0000'0000'0000,
                                                           0xFFF0'0000'0000'0000,
                                                           0x41EF'FFFF'FFE0'0000,
                                                           0x41F0'0000'0000'0000,
                                                           0xBFE0'0000'0000'0000,
                                                           0xBFF0'0000'0000'0000,
                                                           0x4000'0000'0000'0000,
                                                           0x4F00'0000'4F80'0000,
                                                           0x7FC0'0000'BF00'0000,
                                                           0x3FC0'0000'4F7F'FFFF });
            for (auto const low: corners)
                for (auto const high: corners)
                {
                    auto const vector = V128 { .lanes = { low, high } };
                    auto converted = V128 {};
                    if (isDouble)
                        converted.lanes[0] = uint64_t { truncate(std::bit_cast<double>(low)) }
                                             | (uint64_t { truncate(std::bit_cast<double>(high)) } << 32U);
                    else
                        for (auto const lane: std::views::iota(0U, 4U))
                        {
                            auto const bits =
                                static_cast<uint32_t>(vector.lanes[lane / 2] >> (32U * (lane % 2)));
                            auto const value = static_cast<double>(std::bit_cast<float>(bits));
                            converted.lanes[lane / 2] |= uint64_t { truncate(value) } << (32U * (lane % 2));
                        }
                    auto const operands = std::array { vector };
                    INFO(show(vector));
                    CHECK(show(converted)
                          == show(isoline::numerics::evaluateRelaxed(conversion.opcode, 1, operands)));
                }
        }
    }

    SECTION("pmaddubsw and vpdpwssd compute choice 1")
    {
        // pmaddubsw multiplies its first source's bytes, unsigned, by its second's, signed, and sums each
        // pair saturated to 16 bits; vpdpwssd adds to each doubleword of its accumulator the products of its
        // two sources' word pairs, wrapping (Intel SDM). Each row's operands, read from VectorSequences.def:
        // AVX-512 VNNI's EVEX vpdpwssd of a broadcast constant, and AVX-VNNI's VEX one of a pool constant.
        struct DotRow
        {
            SelectionRowId row;
            Mnemonic form;
        };
        auto const dotRow =
            GENERATE(DotRow { SelectionRowId::I32x4RelaxedDotI8x16I7x16AddSProductionAvx512Vnni,
                              Mnemonic::VpdpwssdRRM },
                     DotRow { SelectionRowId::I32x4RelaxedDotI8x16I7x16AddSProductionAvxVnni,
                              Mnemonic::VpdpwssdVexRRR });
        INFO(rowOf(dotRow.row).name);
        auto const& multiply = stepOf(dotRow.row, Mnemonic::PmaddubswRR);
        auto const& accumulate = stepOf(dotRow.row, dotRow.form);
        REQUIRE(accumulate.operands[2].slot == multiply.operands[0].slot);
        // The ones: the broadcast constant, or the pool constant of the temporary the step reads.
        auto const onesOf = [&](SequenceOperand const& operand) -> uint32_t {
            if (operand.slot == SequenceSlot::Constant)
                return static_cast<uint32_t>(operand.value);
            auto const steps = stepsOf(dotRow.row);
            auto const pool = std::ranges::find_if(steps, [&](SequenceStep const& step) {
                return step.kind == SequenceStepKind::Pool && step.operands[0].slot == operand.slot;
            });
            REQUIRE(pool != steps.end());
            REQUIRE(pool->constant == pool->high);
            return static_cast<uint32_t>(pool->constant);
        };
        auto const ones = onesOf(accumulate.operands[3]);
        auto const operandOf = [](SequenceSlot slot) {
            REQUIRE((slot == SequenceSlot::Operand0 || slot == SequenceSlot::Operand1
                     || slot == SequenceSlot::Operand2));
            return static_cast<std::size_t>(std::to_underlying(slot)
                                            - std::to_underlying(SequenceSlot::Operand0));
        };
        auto vectors = vectorsOfEdges();
        vectors.push_back(V128 { .lanes = { 0x8080'8080'8080'8080, 0x7F80'807F'0180'FF80 } });
        for (auto const a: vectors)
            for (auto const b: vectors)
            {
                auto const c = V128 { .lanes = { 0x7FFF'FFFF'8000'0000, 0xFFFF'FFFF'0000'0001 } };
                auto const operands = std::array { a, b, c };
                auto const& unsignedBytes = operands.at(operandOf(multiply.operands[1].slot));
                auto const& signedBytes = operands.at(operandOf(multiply.operands[2].slot));
                auto const& accumulator = operands.at(operandOf(accumulate.operands[1].slot));
                auto sums = std::array<int16_t, 8> {};
                for (auto const pair: std::views::iota(std::size_t { 0 }, std::size_t { 8 }))
                {
                    auto const productOf = [&](std::size_t index) {
                        return int32_t { byteOf(unsignedBytes, index) }
                               * int32_t { static_cast<int8_t>(byteOf(signedBytes, index)) };
                    };
                    auto const sum = productOf(2 * pair) + productOf((2 * pair) + 1);
                    sums.at(pair) = static_cast<int16_t>(std::clamp(sum, -32768, 32767));
                }
                auto result = V128 {};
                for (auto const lane: std::views::iota(std::size_t { 0 }, std::size_t { 4 }))
                {
                    auto const word = [&](std::size_t index) {
                        return int32_t { static_cast<int16_t>(ones >> (16U * (index % 2))) };
                    };
                    auto const start =
                        static_cast<uint32_t>(accumulator.lanes[lane / 2] >> (32U * (lane % 2)));
                    auto const added = start + static_cast<uint32_t>(sums.at(2 * lane) * word(0))
                                       + static_cast<uint32_t>(sums.at((2 * lane) + 1) * word(1));
                    result.lanes[lane / 2] |= uint64_t { added } << (32U * (lane % 2));
                }
                INFO(show(a) << " " << show(b));
                CHECK(show(result)
                      == show(isoline::numerics::evaluateRelaxed(
                          Opcode::I32x4RelaxedDotI8x16I7x16AddS, 1, operands)));
            }
    }
}
