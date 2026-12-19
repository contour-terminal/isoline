// SPDX-License-Identifier: Apache-2.0
// x86-64's integer SIMD lowering (P5b Task 21) executed: every integer and bitwise vector operation compiled
// for x86-64 at every SimdTierTable row (D25, D27) and run on vectors of edge lanes, its result compared bit
// for bit with its numerics kernel (numerics/SimdKernels.hpp), so that each operation's SSE2 fallback runs
// beside the SSSE3, SSE4.1, SSE4.2 and VEX rows above it (D10). Every integer row is selected at some tier,
// and under AVX nothing of their code is legacy SSE (D10's VEX rule). A tier the host lacks is skipped with
// the features it misses named; where the host runs no x86-64 code, every tier is compiled and none run. The
// selection's scans need no host.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/compiler/x86_64/testing/SimdLowering.hpp>
#include <isoline/compiler/x86_64/testing/SimdTiers.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/SimdCases.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::binary::Opcode;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::x86_64::EmitterKind;
using isoline::compiler::x86_64::SelectionRowCount;
using isoline::compiler::x86_64::SelectionRowId;
using isoline::compiler::x86_64::SelectionTable;
using isoline::compiler::x86_64::SimdTierTable;
using isoline::compiler::x86_64::testing::atEveryTier;
using isoline::compiler::x86_64::testing::compileSimd;
using isoline::compiler::x86_64::testing::encodedOf;
using isoline::compiler::x86_64::testing::isLegacySse;
using isoline::compiler::x86_64::testing::Selected;
using isoline::compiler::x86_64::testing::selectEvery;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::simd::casesOf;
using isoline::execution::testing::simd::Lanes;
using isoline::execution::testing::simd::moduleTextOf;
using isoline::execution::testing::simd::runCasesOn;
using isoline::execution::testing::simd::VectorCase;
using isoline::runtime::ExecutionMode;
using isoline::runtime::V128;

namespace
{

/// The integer cases and their module's text: every integer and bitwise operation but i8x16.swizzle, a
/// shuffle by a register, which is Task 23's (D12's ShufflePatternTable).
struct IntegerCases
{
    std::vector<VectorCase> cases = [] {
        auto integers = casesOf(Lanes::Integer);
        std::erase_if(integers, [](VectorCase const& vectorCase) {
            return vectorCase.operation == Operation::I8x16Swizzle;
        });
        return integers;
    }(); ///< Every integer operation Task 21 lowers.
    std::string wat = moduleTextOf(cases); ///< One function of each, in order.
};

/// One shift by a constant count, which a RhsConst32 row folds into an immediate: its operation, and the row
/// that selects it at the SSE2 tier and at AVX2's (without GFNI, whose byte shift rows come first, D29).
struct ConstantShift
{
    Opcode opcode;         ///< The shift.
    SelectionRowId legacy; ///< Its row at the SSE2 tier.
    SelectionRowId vex;    ///< Its row at the AVX2 tier.
};

/// Every shift by a constant count: an immediate shift of its lanes (psllw, pslld, psllq, psraw, psrad,
/// psrlw, psrld, psrlq), a byte shift a word one and a mask of the pool, i8x16.shr_s the words of its
/// bytes, i64x2.shr_s the logical shift and its sign of the pool.
constexpr auto ConstantShifts = std::to_array<ConstantShift>({
    { Opcode::I8x16Shl, SelectionRowId::I8x16ShlImmediate, SelectionRowId::I8x16ShlImmediateAvx },
    { Opcode::I8x16ShrS, SelectionRowId::I8x16ShrSImmediate, SelectionRowId::I8x16ShrSImmediateAvx },
    { Opcode::I8x16ShrU, SelectionRowId::I8x16ShrUImmediate, SelectionRowId::I8x16ShrUImmediateAvx },
    { Opcode::I16x8Shl, SelectionRowId::I16x8ShlImmediate, SelectionRowId::I16x8ShlImmediateAvx },
    { Opcode::I16x8ShrS, SelectionRowId::I16x8ShrSImmediate, SelectionRowId::I16x8ShrSImmediateAvx },
    { Opcode::I16x8ShrU, SelectionRowId::I16x8ShrUImmediate, SelectionRowId::I16x8ShrUImmediateAvx },
    { Opcode::I32x4Shl, SelectionRowId::I32x4ShlImmediate, SelectionRowId::I32x4ShlImmediateAvx },
    { Opcode::I32x4ShrS, SelectionRowId::I32x4ShrSImmediate, SelectionRowId::I32x4ShrSImmediateAvx },
    { Opcode::I32x4ShrU, SelectionRowId::I32x4ShrUImmediate, SelectionRowId::I32x4ShrUImmediateAvx },
    { Opcode::I64x2Shl, SelectionRowId::I64x2ShlImmediate, SelectionRowId::I64x2ShlImmediateAvx },
    { Opcode::I64x2ShrS, SelectionRowId::I64x2ShrSImmediate, SelectionRowId::I64x2ShrSImmediateAvx },
    { Opcode::I64x2ShrU, SelectionRowId::I64x2ShrUImmediate, SelectionRowId::I64x2ShrUImmediateAvx },
});

/// The counts each constant shift is run by: zero, each lane width's edges and past them, a negative one.
constexpr auto ShiftCounts =
    std::to_array<int32_t>({ 0, 1, 3, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, -1 });

/// A module of a function of each of @p shifts by each of @p counts, shift by shift.
[[nodiscard]] std::string constantShiftsTextOf(std::span<ConstantShift const> shifts,
                                               std::span<int32_t const> counts)
{
    auto text = std::string { "(module" };
    for (auto const& shift: shifts)
        for (auto const count: counts)
            text += std::format(" (func (param v128) (result v128) ({} (local.get 0) (i32.const {})))",
                                isoline::binary::opcodeInfo(shift.opcode).text,
                                count);
    return text + ')';
}

/// A module of a function of each shift by a constant count that a row folds, by a count past every lane's
/// width.
[[nodiscard]] std::string constantShiftsText()
{
    return constantShiftsTextOf(ConstantShifts, std::to_array<int32_t>({ 65 }));
}

/// How many functions constantShiftsText() has.
constexpr auto ConstantShiftCount = ConstantShifts.size();

/// A function of each AVX-512 fusion (P5b Task 23c, D23), whose rows no single operation selects: a bitwise
/// tree under each of its roots, a rotate of each width, the VNNI dot-accumulate.
constexpr auto FusionsText = std::string_view {
    "(module"
    " (func (param v128 v128 v128) (result v128) (v128.not (v128.xor (local.get 0) (local.get 1))))"
    " (func (param v128 v128 v128) (result v128) (v128.and (v128.or (local.get 0) (local.get 1)) (local.get "
    "2)))"
    " (func (param v128 v128 v128) (result v128) (v128.andnot (v128.or (local.get 0) (local.get 1)) "
    "(local.get 2)))"
    " (func (param v128 v128 v128) (result v128) (v128.or (v128.and (local.get 0) (local.get 1)) (local.get "
    "2)))"
    " (func (param v128 v128 v128) (result v128) (v128.xor (v128.and (local.get 0) (local.get 1)) (local.get "
    "2)))"
    " (func (param v128 v128 v128) (result v128)"
    "  (v128.or (i32x4.shl (local.get 0) (i32.const 7)) (i32x4.shr_u (local.get 0) (i32.const 25))))"
    " (func (param v128 v128 v128) (result v128)"
    "  (v128.or (i64x2.shl (local.get 0) (i32.const 12)) (i64x2.shr_u (local.get 0) (i32.const 52))))"
    " (func (param v128 v128 v128) (result v128)"
    "  (i32x4.add (i32x4.dot_i16x8_s (local.get 0) (local.get 1)) (local.get 2))))"
};

/// How many functions FusionsText has.
constexpr auto FusionCount = std::size_t { 8 };

/// The module of @p wat, encoded (it must compile).
[[nodiscard]] std::vector<std::byte> bytesOf(std::string_view wat)
{
    auto bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

} // namespace

TEST_CASE("X86_64Simd.integerRowsMatchTheKernels")
{
    // Each integer row against its kernel, bit for bit, in both modes, at every tier: on vectors of every
    // lane width's edges (vectorsOfEdges(): zero, all ones, each width's minimum and maximum, mixed signs)
    // and every pair of them, shift counts past each width, splats of every width's edges.
    auto const integers = IntegerCases {};
    REQUIRE(!integers.cases.empty());
    atEveryTier(integers.wat, [&](CompiledInstance& instance, ExecutionMode mode) {
        CHECK(runCasesOn(instance, integers.cases, mode) > integers.cases.size() * 16);
    });
}

TEST_CASE("X86_64Simd.everyIntegerRowExercised")
{
    // Every selection row of an integer operation is selected at some tier, each tier's selection passing the
    // machine verifier (selectOf()): an operation's SSE2 fallback at the SSE2 tier, its SSSE3, SSE4.1 and
    // SSE4.2 rows at theirs, its VEX row at AVX2's. No row is dead, and none refuses.
    auto const integers = IntegerCases {};
    auto const bytes = bytesOf(integers.wat);
    auto hits = std::vector<uint64_t>(SelectionRowCount, 0);
    // The shifts by a constant count too (their RhsConst32 rows: the immediate shifts, vpsraq's, GFNI's byte
    // shifts), at every tier and with GFNI, which none holds (D29); and the AVX-512 fusions (D23), at every
    // tier, and with AVX-VNNI, which none holds either, for its VEX dot-accumulate.
    auto const constantShifts = bytesOf(constantShiftsText());
    auto const fusions = bytesOf(FusionsText);
    for (auto const& tier: SimdTierTable)
        for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
        {
            auto const count = [&](Selected const& selected) {
                for (auto const& row: SelectionTable)
                    hits[static_cast<std::size_t>(row.row)] += selected.statistics.hitsOf(row.row);
            };
            selectEvery(bytes, integers.cases.size(), tier.features, mode, count);
            selectEvery(constantShifts, ConstantShiftCount, tier.features, mode, count);
            selectEvery(
                constantShifts, ConstantShiftCount, tier.features.with(CpuFeature::Gfni), mode, count);
            selectEvery(fusions, FusionCount, tier.features, mode, count);
            selectEvery(fusions, FusionCount, tier.features.with(CpuFeature::AvxVnni), mode, count);
        }
    auto rows = 0U;
    for (auto const& row: SelectionTable)
    {
        if (!std::ranges::contains(integers.cases, row.root, &VectorCase::operation))
            continue;
        INFO("row never selected: " << row.name);
        CHECK(row.emitter.kind != EmitterKind::Unlowered);
        CHECK(hits[static_cast<std::size_t>(row.row)] != 0);
        ++rows;
    }
    // A VEX row and the SSE2 fallback at least of each.
    CHECK(rows >= integers.cases.size() * 2);
}

TEST_CASE("X86_64Simd.noLegacySseUnderAvx")
{
    // D10: where AVX is the target's, every XMM instruction takes its VEX form, so that no legacy SSE
    // instruction mixes with VEX code (the transition penalty). A scan of the encoded rows of each integer
    // operation's function at every tier with AVX: its argument copies, its moves and its result included.
    auto const integers = IntegerCases {};
    auto const bytes = bytesOf(integers.wat);
    auto scanned = 0U;
    for (auto const& tier: SimdTierTable)
    {
        if (!tier.features.contains(CpuFeature::Avx))
            continue;
        selectEvery(
            bytes, integers.cases.size(), tier.features, ExecutionMode::Production, [&](Selected& selected) {
                INFO("tier " << tier.name << ": " << integers.cases[scanned % integers.cases.size()].text);
                for (auto const& entry: encodedOf(selected))
                {
                    auto const& row = isoline::compiler::x86_64::encodingRow(entry.mnemonic);
                    INFO(row.name);
                    CHECK_FALSE(isLegacySse(row));
                }
                ++scanned;
            });
    }
    CHECK(scanned >= integers.cases.size());
}

TEST_CASE("X86_64Simd.vectorStoreOfAnIntegerResultCompiles")
{
    // v128.store (P5b Task 23: StoreFormTable's V128 row, movdqu) of an integer row's result compiles at
    // every tier.
    auto const module = isoline::execution::testing::moduleOf(
        "(module (memory 1) (func (param i32 v128)"
        " (v128.store (local.get 0) (i8x16.add (local.get 1) (local.get 1)))))");
    for (auto const& tier: SimdTierTable)
    {
        INFO(tier.name);
        auto const code = compileSimd(
            *module,
            isoline::execution::testing::configFor(
                isoline::compiler::machine::Architecture::X64, ExecutionMode::Production, tier.features));
        if (!code)
            UNSCOPED_INFO("refused: " << isoline::compiler::describe(code.error()));
        CHECK(code.has_value());
    }
}

TEST_CASE("X86_64Simd.constantShiftsTakeAnImmediate")
{
    // A shift by a constant count selects its RhsConst32 row at the SSE2 and the AVX2 tier: the count an
    // immediate, masked at selection, where the register rows move it into an XMM register first (blake3's
    // rotations, P5b-c's gate). Without GFNI, whose byte shift rows precede them (D29).
    auto const bytes = bytesOf(constantShiftsText());
    for (auto const& tier: SimdTierTable)
    {
        if (tier.name != "SSE2" && tier.name != "AVX2")
            continue;
        auto shifts = ConstantShifts.begin();
        selectEvery(bytes,
                    ConstantShiftCount,
                    tier.features,
                    ExecutionMode::Production,
                    [&](Selected const& selected) {
                        auto const& shift = *shifts++;
                        INFO(tier.name << ": " << isoline::binary::opcodeInfo(shift.opcode).text);
                        CHECK(selected.statistics.hitsOf(tier.name == "SSE2" ? shift.legacy : shift.vex)
                              == 1);
                    });
    }
}

TEST_CASE("X86_64Simd.constantShiftsMatchTheKernelsAtEveryTier")
{
    // Each shift by a constant count, executed at every tier in both modes, against its kernel on vectors of
    // edges: every count from zero past each lane's width, a negative one too (Wasm's count modulo the
    // width, which the rows fold at selection).
    auto const text = constantShiftsTextOf(ConstantShifts, ShiftCounts);
    auto const vectors = isoline::execution::testing::simd::vectorsOfEdges();
    atEveryTier(text, [&](CompiledInstance& instance, ExecutionMode) {
        auto function = uint32_t { 0 };
        for (auto const& shift: ConstantShifts)
            for (auto const count: ShiftCounts)
            {
                INFO(isoline::binary::opcodeInfo(shift.opcode).text << " by " << count);
                auto const kernel = isoline::numerics::simdShiftKernel(shift.opcode);
                for (auto const vector: vectors)
                {
                    auto const arguments = std::array { isoline::runtime::Value { vector } };
                    auto const result = instance.call(function, arguments);
                    REQUIRE(result.has_value());
                    CHECK(std::get<V128>(result->front()) == kernel(vector, static_cast<uint32_t>(count)));
                }
                ++function;
            }
    });
}

TEST_CASE("X86_64Simd.sequenceConstantsAreMemoryOperands")
{
    // P5b D11: a sequence's constant is the module pool's, the rip-relative memory operand of each step whose
    // form has a memory form reading it from ModRM.rm (memoryFormOf()), and loaded into a register
    // (load-vector-constant) only for a step that reads it elsewhere (pshufb's table): never built through a
    // General register. Each row: an operation at a tier, how many constants it loads, how many operands
    // read one from the pool, and how many distinct ones those name (the function's V128 constants).
    struct ConstantRow
    {
        std::string_view operation;     ///< The function's body, of its two v128 parameters.
        std::string_view tier;          ///< The tier's name (SimdTierTable).
        std::size_t loads = 0;          ///< Its load-vector-constants.
        std::size_t memoryOperands = 0; ///< Its operands of ConstantPool::Module.
        std::size_t distinct = 0;       ///< Its V128 constants.
    };
    auto const row = GENERATE(
        ConstantRow { "i8x16.swizzle (local.get 0) (local.get 1)", "SSSE3", 0, 1, 1 },
        ConstantRow { "i8x16.swizzle (local.get 0) (local.get 1)", "AVX2", 0, 1, 1 },
        ConstantRow { "i8x16.popcnt (local.get 0)", "SSE2", 0, 4, 3 },
        ConstantRow { "i8x16.popcnt (local.get 0)", "SSSE3", 1, 2, 1 },
        ConstantRow { "i8x16.popcnt (local.get 0)", "AVX2", 1, 2, 1 },
        ConstantRow { "f64x2.convert_low_i32x4_u (local.get 0)", "SSE2", 0, 2, 2 },
        ConstantRow { "f64x2.convert_low_i32x4_u (local.get 0)", "AVX2", 0, 2, 2 },
        ConstantRow { "i32x4.trunc_sat_f64x2_u_zero (local.get 0)", "SSE2", 0, 4, 3 },
        ConstantRow { "i32x4.trunc_sat_f64x2_u_zero (local.get 0)", "SSE4.1", 0, 2, 2 },
        ConstantRow { "i32x4.trunc_sat_f64x2_u_zero (local.get 0)", "AVX2", 0, 2, 2 },
        // A v128.const operand alike: none loaded where each step reads it as memory, else one.
        ConstantRow { "i32x4.add (local.get 0) (v128.const i32x4 1 2 3 4)", "SSE2", 0, 1, 1 },
        ConstantRow { "i32x4.add (local.get 0) (v128.const i32x4 1 2 3 4)", "AVX2", 0, 1, 1 },
        ConstantRow { "i32x4.sub (v128.const i32x4 1 2 3 4) (local.get 0)", "AVX2", 1, 0, 0 },
        ConstantRow {
            "i8x16.gt_u (local.get 0) (v128.const i8x16 7 7 7 7 7 7 7 7 7 7 7 7 7 7 7 7)", "AVX2", 0, 1, 1 });
    INFO(row.operation << " at " << row.tier);
    auto const tier =
        std::ranges::find(SimdTierTable, row.tier, &isoline::compiler::x86_64::SimdTierRow::name);
    REQUIRE(tier != SimdTierTable.end());
    auto const bytes = bytesOf(std::string { "(module (func (param v128 v128) (result v128) (" }
                               + std::string { row.operation } + ")))");
    selectEvery(bytes, 1, tier->features, ExecutionMode::Production, [&](Selected& selected) {
        auto const& function = *selected.function;
        auto const names = isoline::compiler::x86_64::testing::namesOf(function);
        CHECK(std::cmp_equal(std::ranges::count(names, std::string_view { "load-vector-constant" }),
                             row.loads));
        auto memoryOperands = std::size_t { 0 };
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
            for (auto const& operand: function.operands(index))
                if (auto const* constant = std::get_if<isoline::compiler::machine::ConstantOperand>(&operand);
                    constant && constant->pool == isoline::compiler::machine::ConstantPool::Module)
                    ++memoryOperands;
        CHECK(memoryOperands == row.memoryOperands);
        CHECK(function.vectorConstants().size() == row.distinct);
        // The splat's way, a General register moved into lane 0 and shuffled, is gone.
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "PshufdRRI" }));
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "VpshufdRRI" }));
    });
}

TEST_CASE("X86_64Simd.constantOperandsExecute")
{
    // A v128.const read from the module's pool as a memory operand (sequenceConstantsAreMemoryOperands), and
    // one loaded where its step cannot read memory, compute what their operations do at every tier.
    constexpr auto Text = std::string_view {
        "(module"
        " (func (param v128) (result v128) (i32x4.add (local.get 0) (v128.const i32x4 1 2 3 4)))"
        " (func (param v128) (result v128)"
        "  (i8x16.gt_u (local.get 0) (v128.const i8x16 7 7 7 7 7 7 7 7 7 7 7 7 7 7 7 7)))"
        " (func (param v128) (result v128) (i32x4.sub (v128.const i32x4 10 20 30 40) (local.get 0))))"
    };
    // Lanes 6, 5, 0 and 0xFFFFFFFF.
    auto const operand = isoline::runtime::V128 { .lanes = { 0x0000'0005'0000'0006, 0xFFFF'FFFF'0000'0000 } };
    auto const expected = std::to_array<isoline::runtime::V128>({
        { .lanes = { 0x0000'0007'0000'0007, 0x0000'0003'0000'0003 } },
        { .lanes = { 0, 0xFFFF'FFFF'0000'0000 } },
        { .lanes = { 0x0000'000F'0000'0004, 0x0000'0029'0000'001E } },
    });
    atEveryTier(Text, [&](CompiledInstance& instance, ExecutionMode) {
        for (auto const [codeIndex, wanted]: core::views::enumerate(expected))
        {
            INFO("function " << codeIndex);
            auto const result = instance.call(static_cast<uint32_t>(codeIndex),
                                              std::vector<isoline::runtime::Value> { operand });
            REQUIRE(result.has_value());
            auto const actual = std::get<isoline::runtime::V128>(result->front());
            CHECK(actual.lanes == wanted.lanes);
        }
    });
}
