// SPDX-License-Identifier: Apache-2.0
// x86-64's float SIMD lowering (P5b Task 22) executed: every vector operation of float lanes, the
// conversions included, compiled for x86-64 at every SimdTierTable row and run on vectors of edge lanes, its
// result compared with its numerics kernel (numerics/SimdKernels.hpp), lane by lane and NaN by NaN (P5b
// Decision D13; #71's Review focus 6: min and max over ±0, NaN, sNaN and ±inf, nearest on ties,
// trunc_sat_f32x4_u, convert_i32x4_u, promote_low of an sNaN, per-lane canonicalization). A tier the host
// lacks is skipped with the features it misses named (D27); where the host runs no x86-64 code, every tier is
// compiled and none run. The selection's scans need no host.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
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
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/translation/VectorTranslation.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/compiler/x86_64/testing/SimdLowering.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/SimdCases.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/numerics/SimdShape.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::Type;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::x86_64::SelectionRowCount;
using isoline::compiler::x86_64::SelectionTable;
using isoline::compiler::x86_64::SimdTierRow;
using isoline::compiler::x86_64::SimdTierTable;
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
using isoline::execution::testing::simd::isNanLane;
using isoline::execution::testing::simd::Lanes;
using isoline::execution::testing::simd::moduleTextOf;
using isoline::execution::testing::simd::runCasesOn;
using isoline::execution::testing::simd::show;
using isoline::execution::testing::simd::VectorCase;
using isoline::execution::testing::simd::vectorsOfEdges;
using isoline::runtime::ExecutionMode;
using isoline::runtime::V128;
using isoline::runtime::Value;

namespace
{

/// The features of @p tier the host lacks, by name; none where it runs the tier.
[[nodiscard]] std::string missingFeaturesOf(SimdTierRow const& tier)
{
    auto const host = isoline::execution::HostCpuFeatureProbe {}.features();
    auto missing = std::string {};
    for (auto const& row: isoline::compiler::machine::CpuFeatureTable)
        if (tier.features.contains(row.feature) && !host.contains(row.feature))
            missing += std::format("{}{}", missing.empty() ? "" : ", ", row.name);
    return missing;
}

/// What a test does at one tier, which @p run is given the compiled instance for: the module compiled in
/// both modes at every tier, run where the host runs the tier. A tier the host lacks is skipped with what it
/// misses named; a host that runs no x86-64 code compiles every tier and runs none, and the test is skipped.
template <typename Run>
void atEveryTier(std::string_view wat, Run const& run)
{
    auto const module = moduleOf(wat);
    auto skipped = std::vector<std::string> {};
    auto executed = 0U;
    for (auto const& tier: SimdTierTable)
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
        SKIP("the code is x86-64's: every tier compiled, none run");
    // Each skipped tier is named twice, once per mode.
    for (auto const& tier: skipped)
        WARN("tier skipped: " << tier);
    WARN(std::format("{} tier runs skipped of {}", skipped.size(), SimdTierTable.size() * 2));
    REQUIRE(executed > 0);
}

/// The float cases and their module's text.
struct FloatCases
{
    std::vector<VectorCase> cases = casesOf(Lanes::Float); ///< Every float operation.
    std::string wat = moduleTextOf(cases);                 ///< One function of each, in order.
};

/// The canonical NaN's bits in a lane of @p lanes.
[[nodiscard]] constexpr uint64_t canonicalNanOf(Type lanes) noexcept
{
    return lanes == Type::F32 ? uint64_t { 0x7FC0'0000 } : uint64_t { 0x7FF8'0000'0000'0000 };
}

/// Lane @p index of @p lanes of @p vector, its bits.
[[nodiscard]] uint64_t laneOf(V128 vector, std::size_t index, Type lanes) noexcept
{
    if (lanes == Type::F64)
        return vector.lanes[index];
    return (vector.lanes[index / 2] >> (32 * (index % 2))) & 0xFFFF'FFFF;
}

/// The result of @p vectorCase's kernel on @p operands.
[[nodiscard]] V128 kernelOf(VectorCase const& vectorCase, std::span<V128 const> operands)
{
    switch (isoline::numerics::simdShape(vectorCase.opcode))
    {
        case isoline::numerics::SimdShape::Unary:
            return isoline::numerics::simdUnaryKernel(vectorCase.opcode)(operands[0]);
        case isoline::numerics::SimdShape::Binary:
            return isoline::numerics::simdBinaryKernel(vectorCase.opcode)(operands[0], operands[1]);
        default: break;
    }
    FAIL("no vector kernel of " << vectorCase.text);
    return V128 {};
}

/// How many of the kernels' NaN lanes the canonicalization test met, and of them, how many a Production
/// lowering left as a NaN other than the canonical one.
struct NanLaneCounts
{
    uint32_t nanLanes = 0;     ///< The kernels' NaN lanes.
    uint32_t nonCanonical = 0; ///< Production NaN lanes that are not the canonical NaN.
};

/// Checks @p actual's lanes of @p lanes against the kernel's @p expected in @p mode: a lane that is no NaN in
/// @p expected equal, a NaN lane the canonical NaN in Deterministic mode and a NaN in Production mode,
/// counted.
void checkLanes(V128 actual, V128 expected, Type lanes, ExecutionMode mode, NanLaneCounts& counts)
{
    auto const count = lanes == Type::F32 ? std::size_t { 4 } : std::size_t { 2 };
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
    {
        auto const actualLane = laneOf(actual, index, lanes);
        if (!isNanLane(expected, index, lanes))
        {
            CHECK(actualLane == laneOf(expected, index, lanes));
            continue;
        }
        ++counts.nanLanes;
        if (mode == ExecutionMode::Deterministic)
            CHECK(actualLane == canonicalNanOf(lanes));
        else
        {
            CHECK(isNanLane(actual, index, lanes));
            if (actualLane != canonicalNanOf(lanes))
                ++counts.nonCanonical;
        }
    }
}

/// The vectors of NaN lanes the canonicalization test runs on: quiet and signalling NaNs of both signs with
/// payloads, among lanes that are none.
[[nodiscard]] std::vector<V128> vectorsOfNans()
{
    return {
        V128 { .lanes = { 0x7F80'0001'3F80'0000, 0xFFC1'2345'8000'0000 } }, // 1, sNaN, −0, −NaN·payload
        V128 { .lanes = { 0x7FA0'0000'7FC0'0001, 0x4040'0000'FF80'0001 } }, // qNaN, sNaN, −sNaN, 3
        V128 { .lanes = { 0x7FF4'0000'0000'0001, 0xFFF8'0000'0000'1234 } }, // sNaN, −qNaN·payload
        V128 { .lanes = { 0x3FF0'0000'0000'0000, 0x7FF0'0000'0000'0002 } }, // 1, sNaN
        V128 { .lanes = { 0x0000'0000'7F80'0000, 0xFF80'0000'7FBF'FFFF } }, // +inf, 0, sNaN, −inf
    };
}

} // namespace

TEST_CASE("X86_64Simd.compiledOnlyThroughATargetThatLowersSimd")
{
    // x86-64 lowers SIMD in part, so CompilerFeatureTable's row does not name it: its backend refuses a SIMD
    // module in checkModule(), and these tests compile through a target that says it lowers SIMD.
    auto const module = moduleOf("(module (func (param v128 v128) (result v128) "
                                 "(f32x4.add (local.get 0) (local.get 1))))");
    auto const config = configFor(Architecture::X64, ExecutionMode::Production, {});
    auto const refused = isoline::execution::testing::compileModule(*module, config);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == isoline::compiler::CompileErrorCode::UnsupportedFeature);
    CHECK(refused.error().feature == isoline::Feature::Simd);
    auto const compiled = compileSimd(*module, config);
    if (!compiled)
        UNSCOPED_INFO("refused: " << isoline::compiler::describe(compiled.error()));
    CHECK(compiled.has_value());
}

TEST_CASE("X86_64Simd.floatRowsMatchTheKernels")
{
    // #71's Review focus 6 on every lane, in both modes, at every tier: each float row against its kernel on
    // vectors of every float class (vectorsOfEdges(): ±0, ±inf, quiet and signalling NaNs with payloads, a
    // subnormal, halves for nearest's ties, values past the conversions' ranges) and every pair of them.
    auto const floats = FloatCases {};
    REQUIRE(!floats.cases.empty());
    atEveryTier(floats.wat, [&](CompiledInstance& instance, ExecutionMode mode) {
        CHECK(runCasesOn(instance, floats.cases, mode) > floats.cases.size() * 16);
    });
}

TEST_CASE("X86_64Simd.deterministicLanesAreCanonical")
{
    // Per-lane canonicalization (D13): in Deterministic mode, a lane the kernel makes a NaN is exactly the
    // canonical NaN, positive and quiet, whatever NaN x86-64 made (minps's and the conversions' default NaN
    // is negative, 0xFFC00000), and every other lane is the kernel's, untouched; in Production mode the lanes
    // that are no NaN are the same. Across the cases, some Production NaN lane is not canonical: what makes
    // the canonicalization more than the identity.
    auto const floats = FloatCases {};
    auto counts = NanLaneCounts {};
    atEveryTier(floats.wat, [&](CompiledInstance& instance, ExecutionMode mode) {
        auto vectors = vectorsOfNans();
        std::ranges::copy(vectorsOfEdges() | std::views::take(4), std::back_inserter(vectors));
        for (auto const [codeIndex, vectorCase]: core::views::enumerate(floats.cases))
        {
            auto const lanes = isoline::compiler::translation::vectorNanLanesOf(vectorCase.operation);
            auto const shape = isoline::numerics::simdShape(vectorCase.opcode);
            if (!lanes
                || (shape != isoline::numerics::SimdShape::Unary
                    && shape != isoline::numerics::SimdShape::Binary))
                continue;
            INFO(vectorCase.text);
            for (auto const a: vectors)
                for (auto const b: vectors)
                {
                    auto const operands = std::array { a, b };
                    auto const arity = shape == isoline::numerics::SimdShape::Unary ? 1U : 2U;
                    auto const arguments =
                        arity == 1 ? std::vector<Value> { a } : std::vector<Value> { a, b };
                    auto const result = instance.call(static_cast<uint32_t>(codeIndex), arguments);
                    REQUIRE(result.has_value());
                    auto const actual = std::get<V128>(result->front());
                    auto const expected = kernelOf(vectorCase, std::span { operands }.first(arity));
                    INFO("operands " << show(a) << " " << show(b) << ": " << show(actual) << ", the kernel "
                                     << show(expected));
                    checkLanes(actual, expected, *lanes, mode, counts);
                }
        }
    });
    CHECK(counts.nanLanes > 0);
    CHECK(counts.nonCanonical > 0);
}

namespace
{

/// Every float case's module, and functions that multiply and then add or subtract, which a fusing
/// lowering would make one instruction of.
[[nodiscard]] std::string scannedModuleText(std::span<VectorCase const> cases)
{
    auto text = moduleTextOf(cases);
    text.pop_back();
    for (auto const shape: { "f32x4", "f64x2" })
        for (auto const operation: { "add", "sub" })
            text += std::format(" (func (param v128 v128 v128) (result v128) ({0}.{1} ({0}.mul (local.get 0)"
                                " (local.get 1)) (local.get 2)))",
                                shape,
                                operation);
    return text + ")";
}

/// The forms of FMA3, which only relaxed SIMD's madd and nmadd may select (P5b Decision D14).
[[nodiscard]] bool isFused(std::string_view form) noexcept
{
    return form.starts_with("Vfmadd") || form.starts_with("Vfnmadd") || form.starts_with("Vfmsub")
           || form.starts_with("Vfnmsub");
}

/// Every function of @p bytes, selected for @p features in @p mode: what each row's scan reads.
template <typename Visit>
void selectEvery(std::vector<std::byte> const& bytes,
                 std::size_t functions,
                 CpuFeatures features,
                 ExecutionMode mode,
                 Visit const& visit)
{
    for (auto const codeIndex: std::views::iota(std::size_t { 0 }, functions))
    {
        auto options = simdSelection(features);
        options.translation.mode = mode;
        options.translation.codeIndex = static_cast<uint32_t>(codeIndex);
        auto const selected = selectOf(bytes, options);
        visit(*selected);
    }
}

} // namespace

TEST_CASE("X86_64Simd.neverFusesUnlessRelaxed")
{
    // A scan of every float row's selection, and of a multiply then an add or a subtract, at every tier and
    // in both modes: no FMA3 form, not even where the tier has FMA. Wasm's float SIMD rounds each operation;
    // only relaxed SIMD's madd and nmadd may fuse (D14).
    auto const floats = FloatCases {};
    auto const text = scannedModuleText(floats.cases);
    auto const bytes = isoline::text::compileText(text, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto scanned = 0U;
    for (auto const& tier: SimdTierTable)
        for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
            selectEvery(*bytes, floats.cases.size() + 4, tier.features, mode, [&](auto const& selected) {
                INFO("tier " << tier.name << ", mode " << static_cast<int>(mode));
                for (auto const name: namesOf(*selected.function))
                {
                    INFO(name);
                    CHECK_FALSE(isFused(name));
                }
                ++scanned;
            });
    CHECK(scanned == SimdTierTable.size() * 2 * (floats.cases.size() + 4));
}

TEST_CASE("X86_64Simd.everyFloatRowExercised")
{
    // Every selection row of a float operation and of canonicalizeNanVector is selected at some tier, in some
    // mode: each tier's rows run where floatRowsMatchTheKernels runs it, and no row is dead.
    auto const floats = FloatCases {};
    auto const bytes = isoline::text::compileText(floats.wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto hits = std::vector<uint64_t>(SelectionRowCount, 0);
    for (auto const& tier: SimdTierTable)
        for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
            selectEvery(*bytes, floats.cases.size(), tier.features, mode, [&](auto const& selected) {
                for (auto const& row: SelectionTable)
                    hits[static_cast<std::size_t>(row.row)] += selected.statistics.hitsOf(row.row);
            });
    auto const isFloatRoot = [&](Operation root) {
        return root == Operation::CanonicalizeNanVector
               || std::ranges::contains(floats.cases, root, &VectorCase::operation);
    };
    auto rows = 0U;
    for (auto const& row: SelectionTable)
    {
        if (!isFloatRoot(row.root))
            continue;
        INFO("row never selected: " << row.name);
        CHECK(row.emitter.kind != isoline::compiler::x86_64::EmitterKind::Unlowered);
        CHECK(hits[static_cast<std::size_t>(row.row)] != 0);
        ++rows;
    }
    CHECK(rows > floats.cases.size());
}

namespace
{

/// Whether @p row is a legacy SSE form of an XMM register: neither a VEX nor an EVEX prefix, an XMM operand
/// (D10 forbids one in code selected for AVX: the SSE/AVX transition; an AVX-512 row's EVEX form is none).
[[nodiscard]] bool isLegacySse(isoline::compiler::x86_64::EncodingRow const& row) noexcept
{
    using isoline::compiler::x86_64::OperandKind;
    using isoline::compiler::x86_64::PrefixKind;
    auto const kind = isoline::compiler::x86_64::prefixRow(row.prefix).kind;
    return kind != PrefixKind::Vex && kind != PrefixKind::Evex
           && std::ranges::any_of(row.slots,
                                  [](auto const& slot) { return slot.kind == OperandKind::Vector; });
}

/// A function of more vectors live across a call than the XMM registers hold (its parameters, which a call
/// clobbers), so that the allocator moves, spills and reloads them, and of a select of two vectors.
[[nodiscard]] std::string spillingModuleText()
{
    constexpr auto Live = 20;
    auto params = std::string {};
    auto sum = std::string { "(call $g (local.get 0))" };
    for (auto const index: std::views::iota(0, Live))
    {
        params += " v128";
        sum = std::format("(f32x4.add {} (local.get {}))", sum, index);
    }
    return std::format("(module (func $g (param v128) (result v128) (local.get 0))"
                       " (func (param{} i32) (result v128)"
                       "  (select {} (local.get 1) (local.get {}))))",
                       params,
                       sum,
                       Live);
}

} // namespace

TEST_CASE("X86_64Simd.noLegacySseMovesUnderAvx")
{
    // D10: under AVX every XMM instruction is VEX, the allocator's moves, spills and reloads of vectors among
    // them, and a select of vectors. A function that keeps more vectors live across calls than registers
    // hold, encoded for the AVX2 tier, has no legacy SSE form; and does have VEX moves, spills and reloads.
    auto const bytes = isoline::text::compileText(spillingModuleText(), isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const& tier = *std::ranges::find(SimdTierTable, std::string_view { "AVX2" }, &SimdTierRow::name);
    auto options = simdSelection(tier.features);
    options.translation.codeIndex = 1;
    auto selected = selectOf(*bytes, options);
    auto names = std::vector<std::string_view> {};
    for (auto const& entry: isoline::compiler::x86_64::testing::encodedOf(*selected))
    {
        auto const& row = isoline::compiler::x86_64::encodingRow(entry.mnemonic);
        INFO(row.name);
        CHECK_FALSE(isLegacySse(row));
        names.push_back(row.name);
    }
    INFO(std::ranges::fold_left(names, std::string {}, [](std::string text, std::string_view name) {
        return std::move(text) + " " + std::string { name };
    }));
    CHECK(std::ranges::contains(names, std::string_view { "VmovupsMR" }));
    CHECK(std::ranges::contains(names, std::string_view { "VmovupsRM" }));
    // The AVX-512 tiers too, the spilling function and an operation only an EVEX row lowers (vpmullq): their
    // EVEX forms are no legacy SSE either.
    auto const evex = isoline::text::compileText(
        "(module (func (param v128 v128) (result v128) (i64x2.mul (local.get 0) (local.get 1))))",
        isoline::text::TextLimits {});
    REQUIRE(evex.has_value());
    auto evexNames = std::vector<std::string_view> {};
    for (auto const& wide: SimdTierTable)
    {
        if (!wide.features.contains(isoline::compiler::machine::CpuFeature::Avx512F))
            continue;
        INFO("tier " << wide.name);
        for (auto const& [module, codeIndex]: { std::pair { &*bytes, 1U }, std::pair { &*evex, 0U } })
        {
            auto wideOptions = simdSelection(wide.features);
            wideOptions.translation.codeIndex = codeIndex;
            auto const wideSelected = selectOf(*module, wideOptions);
            for (auto const& entry: isoline::compiler::x86_64::testing::encodedOf(*wideSelected))
            {
                auto const& row = isoline::compiler::x86_64::encodingRow(entry.mnemonic);
                INFO(row.name);
                CHECK_FALSE(isLegacySse(row));
                if (isoline::compiler::x86_64::prefixRow(row.prefix).kind
                    == isoline::compiler::x86_64::PrefixKind::Evex)
                    evexNames.push_back(row.name);
            }
        }
    }
    CHECK_FALSE(evexNames.empty());
}
