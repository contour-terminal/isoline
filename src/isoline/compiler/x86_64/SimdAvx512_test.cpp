// SPDX-License-Identifier: Apache-2.0
// x86-64's AVX-512 single-operation rows (P5b Task 23b, Decision D23): each selected at the AVX-512 tiers
// before its operation's AVX2 row, and never below them; its sequence's length D23's; its executed corners
// (#71's Review focus 6 and 11) the numerics kernels', lane by lane, at the AVX-512 tiers the host runs (D27:
// a tier the host lacks is skipped with its missing features named); vrangeps's immediate checked against the
// instruction's documented rule without a host; and k1 row scratch (D26).

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/compiler/x86_64/testing/SimdLowering.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/SimdCases.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::compiler::intermediate::Operation;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::x86_64::encodingRow;
using isoline::compiler::x86_64::Mnemonic;
using isoline::compiler::x86_64::OperandKind;
using isoline::compiler::x86_64::SelectionRowId;
using isoline::compiler::x86_64::SelectionTable;
using isoline::compiler::x86_64::SimdTierRow;
using isoline::compiler::x86_64::SimdTierTable;
using isoline::compiler::x86_64::VectorSequence;
using isoline::compiler::x86_64::testing::CanonicalNanOperations;
using isoline::compiler::x86_64::testing::compileSimd;
using isoline::compiler::x86_64::testing::instantiateSimd;
using isoline::compiler::x86_64::testing::namesOf;
using isoline::compiler::x86_64::testing::selectOf;
using isoline::compiler::x86_64::testing::simdSelection;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::configFor;
using isoline::execution::testing::hostRuns;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::simd::casesOf;
using isoline::execution::testing::simd::Lanes;
using isoline::execution::testing::simd::matches;
using isoline::execution::testing::simd::moduleTextOf;
using isoline::execution::testing::simd::runCasesOn;
using isoline::execution::testing::simd::show;
using isoline::execution::testing::simd::VectorCase;
using isoline::runtime::ExecutionMode;
using isoline::runtime::V128;
using isoline::runtime::Value;

namespace
{

/// One D23 "pays" row of this task: the operation's text, its AVX-512 row, the instructions it emits (D23's
/// "After", copies and the zero idiom left out, as D23 leaves constant loads out) and the lowest tier
/// selecting it.
struct Avx512Row
{
    std::string_view text;   ///< The instruction, as the text format spells it.
    SelectionRowId row;      ///< Its AVX-512 row.
    std::size_t length;      ///< What the row emits: D23's "After".
    std::string_view lowest; ///< The lowest SimdTierTable row whose features it needs.
    std::size_t arity;       ///< How many v128 operands the operation takes.
};

/// D23's rows this task lowers. f32x4/f64x2 min and max are 3, not D23's 1: vrangeps gives the other operand
/// where one is a quiet NaN (Intel SDM, VRANGEPS, Table 5-23), which Wasm makes a NaN, so cmpunordps and a
/// vpternlog selecting the canonical NaN in its unordered lanes follow it (VectorSequences.def).
constexpr auto Avx512Rows = std::to_array<Avx512Row>({
    { "f32x4.min", SelectionRowId::F32x4MinAvx512, 3, "AVX-512", 2 },
    { "f32x4.max", SelectionRowId::F32x4MaxAvx512, 3, "AVX-512", 2 },
    { "f64x2.min", SelectionRowId::F64x2MinAvx512, 3, "AVX-512", 2 },
    { "f64x2.max", SelectionRowId::F64x2MaxAvx512, 3, "AVX-512", 2 },
    { "f32x4.convert_i32x4_u", SelectionRowId::F32x4ConvertI32x4UAvx512, 1, "AVX-512", 1 },
    { "f64x2.convert_low_i32x4_u", SelectionRowId::F64x2ConvertLowI32x4UAvx512, 1, "AVX-512", 1 },
    { "i32x4.trunc_sat_f32x4_u", SelectionRowId::I32x4TruncSatF32x4UAvx512, 2, "AVX-512", 1 },
    { "i32x4.trunc_sat_f64x2_u_zero", SelectionRowId::I32x4TruncSatF64x2UZeroAvx512, 2, "AVX-512", 1 },
    { "i32x4.trunc_sat_f32x4_s", SelectionRowId::I32x4TruncSatF32x4SAvx512, 4, "AVX-512", 1 },
    { "i32x4.trunc_sat_f64x2_s_zero", SelectionRowId::I32x4TruncSatF64x2SZeroAvx512, 3, "AVX-512", 1 },
    { "i64x2.mul", SelectionRowId::I64x2MulAvx512, 1, "AVX-512", 2 },
    { "i64x2.abs", SelectionRowId::I64x2AbsAvx512, 1, "AVX-512", 1 },
    { "i8x16.popcnt", SelectionRowId::I8x16PopcntAvx512, 1, "AVX-512 full", 1 },
    { "v128.not", SelectionRowId::V128NotAvx512, 1, "AVX-512", 1 },
    { "v128.bitselect", SelectionRowId::V128BitselectAvx512, 1, "AVX-512", 3 },
    { "i8x16.ne", SelectionRowId::I8x16NeAvx512, 2, "AVX-512", 2 },
    { "i16x8.ne", SelectionRowId::I16x8NeAvx512, 2, "AVX-512", 2 },
    { "i32x4.ne", SelectionRowId::I32x4NeAvx512, 2, "AVX-512", 2 },
    { "i64x2.ne", SelectionRowId::I64x2NeAvx512, 2, "AVX-512", 2 },
    { "i64x2.le_s", SelectionRowId::I64x2LeSAvx512, 2, "AVX-512", 2 },
    { "i64x2.ge_s", SelectionRowId::I64x2GeSAvx512, 2, "AVX-512", 2 },
});

/// The SimdTierTable row named @p name.
[[nodiscard]] SimdTierRow const& tierNamed(std::string_view name)
{
    auto const tier = std::ranges::find(SimdTierTable, name, &SimdTierRow::name);
    REQUIRE(tier != SimdTierTable.end());
    return *tier;
}

/// Whether @p tier is an AVX-512 one.
[[nodiscard]] bool isAvx512Tier(SimdTierRow const& tier) noexcept
{
    return tier.features.contains(CpuFeature::Avx512F);
}

/// A module of one function: @p text of its @p arity v128 parameters, the vector returned.
[[nodiscard]] std::string moduleTextOf(std::string_view text, std::size_t arity)
{
    auto operands = std::string {};
    for (auto const index: std::views::iota(std::size_t { 0 }, arity))
        operands += std::format(" (local.get {})", index);
    return std::format("(module (func (param v128 v128 v128) (result v128) ({}{})))", text, operands);
}

/// The binary of @p wat.
[[nodiscard]] std::vector<std::byte> bytesOf(std::string_view wat)
{
    auto bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// The selection of @p bytes' function 0 at @p features in Production mode.
[[nodiscard]] auto selectionAt(std::vector<std::byte> const& bytes, CpuFeatures features)
{
    auto options = simdSelection(features);
    options.translation.mode = ExecutionMode::Production;
    return selectOf(bytes, options);
}

/// The instructions @p names emitted, copies between vector registers left out, and only instructions: what
/// D23 counts.
[[nodiscard]] std::size_t lengthOf(std::vector<std::string_view> const& names)
{
    auto const isInstruction = [](std::string_view name) {
        return std::ranges::any_of(isoline::compiler::x86_64::EncodingTable,
                                   [&](auto const& row) { return row.name == name; });
    };
    return static_cast<std::size_t>(std::ranges::count_if(names, [&](std::string_view name) {
        return isInstruction(name) && name != "MovapsRR" && name != "VmovapsRR" && name != "VxorpsRRR";
    }));
}

/// The features of @p tier the host lacks, by name; none where it runs the tier.
[[nodiscard]] std::string missingFeaturesOf(SimdTierRow const& tier)
{
    auto const host = isoline::execution::HostCpuFeatureProbe {}.features();
    return isoline::compiler::x86_64::namesOf(isoline::compiler::x86_64::missingFeaturesOf(tier, host));
}

/// What a test does at each AVX-512 tier, which @p run is given the compiled instance for: @p wat compiled in
/// both modes, run where the host runs the tier. A tier the host lacks is skipped with what it misses named
/// (D27); a host that runs no x86-64 code compiles every tier and runs none, and the test is skipped.
template <typename Run>
void atEveryAvx512Tier(std::string_view wat, Run const& run)
{
    auto const module = moduleOf(wat);
    auto skipped = std::vector<std::string> {};
    auto executed = 0U;
    for (auto const& tier: SimdTierTable | std::views::filter(isAvx512Tier))
        for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
        {
            INFO("tier " << tier.name << ", mode " << static_cast<int>(mode));
            auto const config = configFor(Architecture::X64, mode, tier.features);
            if (!hostRuns(Architecture::X64))
            {
                auto const code = compileSimd(*module, config);
                if (!code)
                    UNSCOPED_INFO("refused: " << isoline::compiler::describe(code.error()));
                REQUIRE(code.has_value());
                continue;
            }
            if (auto const missing = missingFeaturesOf(tier); !missing.empty())
            {
                skipped.push_back(std::format("{} (no {})", tier.name, missing));
                continue;
            }
            auto instance = instantiateSimd(module, config);
            if (!instance)
                UNSCOPED_INFO("refused: " << isoline::compiler::describe(instance.error()));
            REQUIRE(instance.has_value());
            run(**instance, mode);
            ++executed;
        }
    if (!hostRuns(Architecture::X64))
        SKIP("the code is x86-64's: every AVX-512 tier compiled, none run");
    for (auto const& tier: skipped)
        WARN("tier skipped: " << tier);
    if (executed == 0)
        SKIP("the host runs no AVX-512 tier");
}

/// The cases of @p lanes whose operation has a row in Avx512Rows.
[[nodiscard]] std::vector<VectorCase> avx512CasesOf(Lanes lanes)
{
    auto cases = casesOf(lanes);
    std::erase_if(cases, [](VectorCase const& vectorCase) {
        return !std::ranges::contains(Avx512Rows, vectorCase.text, &Avx512Row::text);
    });
    return cases;
}

/// Four f32 lanes' bits as a vector.
[[nodiscard]] constexpr V128 singlesOf(uint32_t a, uint32_t b, uint32_t c, uint32_t d) noexcept
{
    auto vector = V128 {};
    vector.lanes[0] = uint64_t { a } | (uint64_t { b } << 32U);
    vector.lanes[1] = uint64_t { c } | (uint64_t { d } << 32U);
    return vector;
}

/// The f32 corners #71's Review focus 6 and 11 name: ±0, quiet and signalling NaNs of both signs, ±inf,
/// ±2^31, ±2^32, −1, −0.5, the largest single below 2^32, 1.5 and the largest below 2^31.
constexpr auto SingleCorners = std::to_array<uint32_t>({
    0x0000'0000,
    0x8000'0000,
    0x7FC0'0000,
    0xFFC0'0001,
    0x7F80'0001,
    0xFFA0'0000,
    0x7F80'0000,
    0xFF80'0000,
    0x4F00'0000,
    0xCF00'0000,
    0x4F80'0000,
    0xCF80'0000,
    0xBF80'0000,
    0xBF00'0000,
    0x4F7F'FFFF,
    0x3FC0'0000,
    0x4EFF'FFFF,
});

/// The f64 corners: as SingleCorners, and 2^31 − 1, 2^32 − 1 and either side of 2^31 and 2^32 by a half.
constexpr auto DoubleCorners = std::to_array<uint64_t>({
    0x0000'0000'0000'0000, 0x8000'0000'0000'0000, 0x7FF8'0000'0000'0000, 0xFFF8'0000'0000'0001,
    0x7FF0'0000'0000'0001, 0xFFF4'0000'0000'0000, 0x7FF0'0000'0000'0000, 0xFFF0'0000'0000'0000,
    0x41E0'0000'0000'0000, 0xC1E0'0000'0000'0000, 0x41F0'0000'0000'0000, 0xC1F0'0000'0000'0000,
    0xBFF0'0000'0000'0000, 0xBFE0'0000'0000'0000, 0x41DF'FFFF'FFC0'0000, 0x41EF'FFFF'FFE0'0000,
    0x41DF'FFFF'FFE0'0000, 0x41EF'FFFF'FFF0'0000, 0xC1E0'0000'0010'0000,
});

/// Every vector of four (two) corners of @p lanes: each corner in every lane, beside each other corner.
[[nodiscard]] std::vector<V128> cornerVectorsOf(bool isDouble)
{
    auto vectors = std::vector<V128> {};
    if (isDouble)
    {
        for (auto const a: DoubleCorners)
            for (auto const b: DoubleCorners)
                vectors.push_back(V128 { .lanes = { a, b } });
        return vectors;
    }
    for (auto const a: SingleCorners)
        for (auto const b: SingleCorners)
            vectors.push_back(singlesOf(a, b, b, a));
    return vectors;
}

} // namespace

TEST_CASE("X86_64Simd.avx512RowsAreSelected")
{
    // Each D23 row is the one its operation selects at the AVX-512 tiers that have its features, and emits
    // D23's "After"; below them it is never selected: a float operation takes its AVX2 row, an integer one
    // (whose AVX2 row is Task 21's) refuses until that lands.
    // What every function emits around its operation (the entry's poll, the return), measured on one that
    // returns its parameter.
    auto const frame = lengthOf(
        namesOf(*selectionAt(bytesOf("(module (func (param v128 v128 v128) (result v128) (local.get 0)))"),
                             CpuFeatures {})
                     ->function));
    for (auto const& row: Avx512Rows)
    {
        INFO(row.text);
        auto const bytes = bytesOf(moduleTextOf(row.text, row.arity));
        auto const& lowest = tierNamed(row.lowest);
        for (auto const& tier: SimdTierTable)
        {
            INFO("tier " << tier.name);
            auto const config = configFor(Architecture::X64, ExecutionMode::Production, tier.features);
            if (tier.features.containsAll(lowest.features))
            {
                auto const selected = selectionAt(bytes, tier.features);
                CHECK(selected->statistics.hitsOf(row.row) == 1);
                auto const names = namesOf(*selected->function);
                CHECK(lengthOf(names) == frame + row.length);
                continue;
            }
            auto const& rows = isoline::compiler::x86_64::RowsByOperation[std::to_underlying(
                SelectionTable[std::to_underlying(row.row)].root)];
            auto const isLowered = SelectionTable[rows.end - 1].emitter.kind
                                   != isoline::compiler::x86_64::EmitterKind::Unlowered;
            if (!isLowered)
            {
                auto const code = compileSimd(*moduleOf(moduleTextOf(row.text, row.arity)), config);
                REQUIRE_FALSE(code.has_value());
                CHECK(code.error().code == isoline::compiler::CompileErrorCode::UnsupportedFeature);
                continue;
            }
            auto const selected = selectionAt(bytes, tier.features);
            CHECK(selected->statistics.hitsOf(row.row) == 0);
        }
    }
}

TEST_CASE("X86_64Simd.avx512FloatCorners")
{
    // #71's Review focus 6 and 11 at the AVX-512 tiers: every float D23 row over ±0, quiet and signalling
    // NaNs in either operand, ±inf, ±2^31, ±2^32, −1, −0.5 and the saturations' boundaries, against its
    // numerics kernel lane by lane (a NaN lane the canonical NaN in Deterministic mode, and in Production
    // mode that of either sign from min and max, any NaN from the rest).
    auto const cases = avx512CasesOf(Lanes::Float);
    REQUIRE(cases.size() == 10);
    atEveryAvx512Tier(moduleTextOf(cases), [&](CompiledInstance& instance, ExecutionMode mode) {
        for (auto const [codeIndex, vectorCase]: core::views::enumerate(cases))
        {
            INFO(vectorCase.text);
            auto const isDouble = vectorCase.text.contains("f64x2");
            auto const vectors = cornerVectorsOf(isDouble);
            auto const shape = isoline::numerics::simdShape(vectorCase.opcode);
            for (auto const a: vectors)
                for (auto const b:
                     shape == isoline::numerics::SimdShape::Binary ? vectors : std::vector { a })
                {
                    auto const binary = shape == isoline::numerics::SimdShape::Binary;
                    auto const arguments = binary ? std::vector<Value> { a, b } : std::vector<Value> { a };
                    auto const result = instance.call(static_cast<uint32_t>(codeIndex), arguments);
                    REQUIRE(result.has_value());
                    auto const actual = std::get<V128>(result->front());
                    auto const expected = binary
                                              ? isoline::numerics::simdBinaryKernel(vectorCase.opcode)(a, b)
                                              : isoline::numerics::simdUnaryKernel(vectorCase.opcode)(a);
                    INFO("operands " << show(a) << " " << show(b) << ": " << show(actual) << ", the kernel "
                                     << show(expected));
                    CHECK(matches(actual, expected, vectorCase.operation, mode, CanonicalNanOperations));
                }
        }
    });
}

TEST_CASE("X86_64Simd.avx512IntegerRowsMatchTheKernels")
{
    // The integer D23 rows (i64x2.mul, abs, popcnt, not, bitselect, ne, le_s, ge_s) at the AVX-512 tiers, on
    // every vector of edges and every pair, against their kernels. i8x16.popcnt needs BITALG, so this module
    // compiles at the AVX-512 full tier alone; the rest compile at both.
    auto cases = avx512CasesOf(Lanes::Integer);
    REQUIRE(cases.size() == 11);
    auto popcount = std::vector<VectorCase> {};
    std::ranges::copy_if(cases, std::back_inserter(popcount), [](VectorCase const& vectorCase) {
        return vectorCase.text == "i8x16.popcnt";
    });
    std::erase_if(cases, [](VectorCase const& vectorCase) { return vectorCase.text == "i8x16.popcnt"; });
    auto const module = moduleOf(moduleTextOf(popcount));
    auto const full = tierNamed("AVX-512 full");
    for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
    {
        auto const config = configFor(Architecture::X64, mode, full.features);
        if (!hostRuns(Architecture::X64) || !missingFeaturesOf(full).empty())
        {
            CHECK(compileSimd(*module, config).has_value());
            continue;
        }
        auto instance = instantiateSimd(module, config);
        REQUIRE(instance.has_value());
        CHECK(runCasesOn(**instance, popcount, mode) > 16);
    }
    atEveryAvx512Tier(moduleTextOf(cases), [&](CompiledInstance& instance, ExecutionMode mode) {
        CHECK(runCasesOn(instance, cases, mode) > cases.size() * 16);
    });
}

namespace
{

/// Whether the @p bits wide lane @p x is a NaN.
[[nodiscard]] bool isNanOf(uint64_t x, unsigned bits) noexcept
{
    auto const sign = uint64_t { 1 } << (bits - 1);
    auto const exponent = bits == 32 ? uint64_t { 0x7F80'0000 } : uint64_t { 0x7FF0'0000'0000'0000 };
    return (x & ~sign) > exponent;
}

/// vrangeps's rule for one lane of @p bits wide (Intel SDM, VRANGEPS/VRANGEPD: RangeSP, Tables 5-23 and
/// 5-24), under @p immediate's comparison (bits 1:0, min or max) and sign control (bits 3:2).
[[nodiscard]] uint64_t rangeOf(uint64_t a, uint64_t b, uint8_t immediate, unsigned bits)
{
    auto const sign = uint64_t { 1 } << (bits - 1);
    auto const quietBit = bits == 32 ? uint64_t { 0x0040'0000 } : uint64_t { 0x0008'0000'0000'0000 };
    auto const isSignalling = [&](uint64_t x) {
        return isNanOf(x, bits) && (x & quietBit) == 0;
    };
    if (isSignalling(a))
        return a | quietBit;
    if (isSignalling(b))
        return b | quietBit;
    auto const toDouble = [&](uint64_t x) {
        return bits == 32 ? static_cast<double>(std::bit_cast<float>(static_cast<uint32_t>(x)))
                          : std::bit_cast<double>(x);
    };
    auto const control = unsigned { immediate };
    auto const isMax = (control & 0b11U) == 0b01U;
    REQUIRE((control & 0b10U) == 0); // min or max, not their magnitudes'
    auto selected = uint64_t { 0 };
    if (isNanOf(b, bits))
        selected = a;
    else if (isNanOf(a, bits))
        selected = b;
    else if ((a & ~sign) == 0 && (b & ~sign) == 0 && a != b)
        selected = isMax ? 0 : sign;
    else
        selected = (toDouble(a) <= toDouble(b)) != isMax ? a : b;
    switch ((control >> 2U) & 0b11U)
    {
        case 0b00U: return (a & sign) | (selected & ~sign);
        case 0b01U: return selected;
        case 0b10U: return selected & ~sign;
        default: return selected | sign;
    }
}

/// vpternlog's rule (Intel SDM, VPTERNLOGD/Q): each bit of the result @p immediate's bit at the index the
/// three operands' bits make, @p a's the highest.
[[nodiscard]] uint64_t ternaryLogicOf(uint64_t a, uint64_t b, uint64_t c, uint8_t immediate) noexcept
{
    auto result = uint64_t { 0 };
    for (auto const bit: std::views::iota(0U, 64U))
    {
        auto const index = (((a >> bit) & 1U) << 2U) | (((b >> bit) & 1U) << 1U) | ((c >> bit) & 1U);
        result |= uint64_t { (unsigned { immediate } >> index) & 1U } << bit;
    }
    return result;
}

/// One @p bits wide lane of @p sequence (a min or max row of VectorSequences.def) on @p a and @p b, each of
/// its steps by its instruction's documented rule: vrangeps by rangeOf(), cmpps's unord predicate (3) the
/// unordered lanes' all-ones mask, orps, and vpternlog by ternaryLogicOf() (a broadcast constant every
/// lane's).
[[nodiscard]] uint64_t laneOfSequence(VectorSequence sequence, uint64_t a, uint64_t b, unsigned bits)
{
    using isoline::compiler::x86_64::SequenceOperand;
    using isoline::compiler::x86_64::SequenceSlot;
    auto const ones = bits == 64 ? ~uint64_t { 0 } : uint64_t { 0xFFFF'FFFF };
    auto registers = std::array<std::optional<uint64_t>, std::to_underlying(SequenceSlot::Constant) + 1> {};
    registers[std::to_underlying(SequenceSlot::Operand0)] = a;
    registers[std::to_underlying(SequenceSlot::Operand1)] = b;
    auto const valueOf = [&](SequenceOperand const& operand) {
        if (operand.slot == SequenceSlot::Constant)
            return static_cast<uint64_t>(operand.value) & ones;
        auto const& value = registers[std::to_underlying(operand.slot)];
        REQUIRE(value.has_value());
        return *value;
    };
    auto const immediateOf = [](SequenceOperand const& operand) {
        REQUIRE(operand.slot == SequenceSlot::Immediate);
        return static_cast<uint8_t>(operand.value);
    };
    auto const& row = isoline::compiler::x86_64::vectorSequenceRow(sequence);
    for (auto const& step: std::span { row.steps.data(), row.count })
    {
        INFO("step " << encodingRow(step.form).name);
        REQUIRE(step.kind == isoline::compiler::x86_64::SequenceStepKind::Instruction);
        REQUIRE(step.mask == isoline::compiler::x86_64::Opmask::K0);
        auto const operands = std::span { step.operands.data(), step.count };
        auto result = uint64_t { 0 };
        switch (step.form)
        {
            case Mnemonic::VrangepsRRRI:
            case Mnemonic::VrangepdRRRI:
                result = rangeOf(valueOf(operands[1]), valueOf(operands[2]), immediateOf(operands[3]), bits);
                break;
            case Mnemonic::CmppsRRI:
            case Mnemonic::CmppdRRI:
                REQUIRE(immediateOf(operands[3]) == 3);
                result =
                    isNanOf(valueOf(operands[1]), bits) || isNanOf(valueOf(operands[2]), bits) ? ones : 0;
                break;
            case Mnemonic::OrpsRR: result = valueOf(operands[1]) | valueOf(operands[2]); break;
            case Mnemonic::VpternlogdRRMI:
            case Mnemonic::VpternlogqRRMI:
                result = ternaryLogicOf(valueOf(operands[1]),
                                        valueOf(operands[2]),
                                        valueOf(operands[3]),
                                        immediateOf(operands[4]))
                         & ones;
                break;
            default: FAIL("a step the emulation does not know"); break;
        }
        registers[std::to_underlying(operands[0].slot)] = result;
    }
    auto const& result = registers[std::to_underlying(SequenceSlot::Result)];
    REQUIRE(result.has_value());
    return *result;
}

} // namespace

TEST_CASE("X86_64Simd.avx512MinMaxFollowsVrange")
{
    // Without an AVX-512 host: the min and max sequences of VectorSequences.def, emulated step by step by
    // their instructions' documented rules (vrangeps, cmpunordps, the select of the canonical NaN), equal
    // Wasm's min and max (the numerics kernels) on every pair of corners: signed zeros in both orders, NaNs
    // of either kind in either operand, infinities; and every NaN lane is the canonical NaN, as Wasm's spec
    // tests ask (nan:canonical) and the AVX2 rows give. Clearing the sign-control bits fails it on (+0, −0),
    // and an or of the unordered mask in place of the select on every NaN lane.
    struct MinMax
    {
        VectorSequence sequence;
        isoline::binary::Opcode opcode;
        Operation operation;
        unsigned bits;
    };
    using enum VectorSequence;
    using isoline::binary::Opcode;
    for (auto const& minMax: std::to_array<MinMax>({
             { MinimumSinglesAvx512, Opcode::F32x4Min, Operation::F32x4Min, 32 },
             { MaximumSinglesAvx512, Opcode::F32x4Max, Operation::F32x4Max, 32 },
             { MinimumDoublesAvx512, Opcode::F64x2Min, Operation::F64x2Min, 64 },
             { MaximumDoublesAvx512, Opcode::F64x2Max, Operation::F64x2Max, 64 },
         }))
    {
        auto const kernel = isoline::numerics::simdBinaryKernel(minMax.opcode);
        auto const wide = minMax.bits == 64;
        auto const corners = wide ? std::vector<uint64_t>(DoubleCorners.begin(), DoubleCorners.end())
                                  : std::vector<uint64_t>(SingleCorners.begin(), SingleCorners.end());
        for (auto const a: corners)
            for (auto const b: corners)
            {
                auto const lane = laneOfSequence(minMax.sequence, a, b, minMax.bits);
                INFO(std::format("{:#x} and {:#x}: {:#x}", a, b, lane));
                auto const vectorOf = [&](uint64_t x) {
                    return wide ? V128 { .lanes = { x, x } }
                                : singlesOf(static_cast<uint32_t>(x),
                                            static_cast<uint32_t>(x),
                                            static_cast<uint32_t>(x),
                                            static_cast<uint32_t>(x));
                };
                auto const expected = kernel(vectorOf(a), vectorOf(b));
                CHECK(matches(vectorOf(lane),
                              expected,
                              minMax.operation,
                              ExecutionMode::Production,
                              CanonicalNanOperations));
            }
    }
}

TEST_CASE("X86_64Simd.kRegistersAreRowScratch")
{
    using isoline::compiler::x86_64::SequenceSlot;
    using isoline::compiler::x86_64::SequenceStep;
    using namespace isoline::compiler::x86_64::sequences;
    SECTION("a sequence reads k1 only after writing it, and no other row names an opmask register")
    {
        // The static half (VectorSequences.hpp's isWellFormed()): a sequence that reads k1 before it writes
        // it is refused, and one that writes it first accepted.
        auto const written = isoline::compiler::x86_64::sequenceOf(
            VectorSequence::TruncateSaturatingSignedAvx512,
            {
                step(Mnemonic::VcmppsKRRI, { K1, Op0, Op1, imm(0x1D) }),
                masked(step(Mnemonic::VpternlogdRRRI, { Res, Op0, Op0, Op0, imm(0x55) })),
            });
        CHECK(isoline::compiler::x86_64::isWellFormed(written));
        auto const unwritten = isoline::compiler::x86_64::sequenceOf(
            VectorSequence::TruncateSaturatingSignedAvx512,
            { masked(step(Mnemonic::VpternlogdRRRI, { Res, Op0, Op0, Op0, imm(0x55) })) });
        CHECK_FALSE(isoline::compiler::x86_64::isWellFormed(unwritten));
        for (auto const& row: SelectionTable)
            if (row.emitter.form != Mnemonic::Ud2)
            {
                INFO(row.name);
                CHECK_FALSE(std::ranges::contains(encodingRow(row.emitter.form).slots,
                                                  OperandKind::Opmask,
                                                  &isoline::compiler::x86_64::OperandSlot::kind));
            }
    }
    SECTION("in selected code, every read of k1 follows its write in the same block, with no call between")
    {
        // The machine half, at the AVX-512 full tier, over every row writing k1 twice in a row: each opmask
        // operand read, and each instance's write mask, is preceded in its block by a write of k1 since the
        // last call or block start.
        auto const bytes = bytesOf("(module (func (param v128) (result v128) (i32x4.trunc_sat_f32x4_s "
                                   "(i32x4.trunc_sat_f32x4_s (local.get 0)))))");
        auto const selected = selectionAt(bytes, tierNamed("AVX-512 full").features);
        auto const& function = *selected->function;
        auto reads = 0U;
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        {
            auto isWritten = false;
            for (auto const index: function.instructions(isoline::compiler::machine::BlockId { block }))
            {
                auto const mnemonic =
                    isoline::compiler::x86_64::mnemonicOf(function.instruction(index).opcode);
                if (!mnemonic)
                {
                    isWritten = false; // a pseudo-instruction (a call among them) ends the row
                    continue;
                }
                auto const& row = encodingRow(*mnemonic);
                auto const options =
                    isoline::compiler::x86_64::evexOptionsOf(function.instruction(index).options);
                if (options.mask != isoline::compiler::x86_64::Opmask::K0)
                {
                    CHECK(isWritten);
                    ++reads;
                }
                for (auto const& slot: row.slots)
                    if (slot.kind == OperandKind::Opmask)
                    {
                        if (slot.role == isoline::compiler::machine::OperandRole::Def)
                            isWritten = true;
                        else
                        {
                            CHECK(isWritten);
                            ++reads;
                        }
                    }
            }
        }
        CHECK(reads == 2);
    }
}
