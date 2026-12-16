// SPDX-License-Identifier: Apache-2.0
// x86-64's relaxed SIMD rows (P5b Task 23, Decision D14) executed at every SimdTierTable row: in Production
// mode each relaxed operator's production row computes the choice X64RelaxedChoiceTable records for the
// row its tier selects, against that choice's kernel (numerics::evaluateRelaxed()); in Deterministic mode
// each computes the text's deterministic profile (RelaxedChoicePolicy::deterministic()), its NaN lanes
// canonical, with FMA and without. The operands are RelaxedOperands::Any's: edge lanes and lanes of no
// pattern, where the choices differ. A tier the host lacks is skipped with the features it misses named;
// where the host runs no x86-64 code, every tier is compiled and none run.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/RelaxedChoices.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/compiler/x86_64/testing/SimdLowering.hpp>
#include <isoline/compiler/x86_64/testing/SimdTiers.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::x86_64::SimdTierTable;
using isoline::compiler::x86_64::testing::atTiers;
using isoline::compiler::x86_64::testing::TierRun;
using isoline::execution::testing::moduleOf;
using isoline::runtime::ExecutionMode;
using isoline::runtime::V128;
using isoline::runtime::Value;

namespace
{

/// @p low and @p high as a vector.
[[nodiscard]] constexpr V128 vectorOf(uint64_t low, uint64_t high) noexcept
{
    return V128 { .lanes = { low, high } };
}

/// Two 32-bit lanes as a word.
[[nodiscard]] constexpr uint64_t pairOf(uint32_t low, uint32_t high) noexcept
{
    return low | (uint64_t { high } << 32U);
}

/// The vectors each operator runs on (RelaxedOperands::Any): lanes of every float class, the integer and
/// byte extremes, swizzle's indices in range, past 16 and past 128, the dot products' -128 · -128 pairs,
/// masks of mixed top bits, sums whose fused and unfused roundings differ; and 12 of no pattern (a fixed
/// LCG).
[[nodiscard]] std::vector<V128> relaxedOperands()
{
    auto vectors = std::vector<V128> {
        vectorOf(0, 0),
        vectorOf(~uint64_t { 0 }, ~uint64_t { 0 }),
        vectorOf(0x8080'8080'8080'8080, 0x8080'8080'8080'8080),
        vectorOf(0x7F7F'7F7F'7F7F'7F7F, 0x0102'0304'1011'8F10),
        vectorOf(0x8000'7FFF'8000'8000, 0x0001'FFFF'7FFF'8000),
        vectorOf(pairOf(0x3FC0'0000, 0xC010'0000), pairOf(0x7FC0'0001, 0x8000'0000)),
        vectorOf(pairOf(0x7F80'0000, 0xFF80'0000), pairOf(0x0000'0000, 0x4F80'0000)),
        vectorOf(pairOf(0x3F80'0001, 0x4B80'0001), pairOf(0xCF00'0001, 0x3EAA'AAAB)),
        vectorOf(0x3FF8'0000'0000'0000, 0x8000'0000'0000'0000),
        vectorOf(0x7FF4'0000'0000'0001, 0x41F0'0000'0000'0000),
        vectorOf(0x3FF0'0000'0000'0001, 0x3FD5'5555'5555'5555),
        vectorOf(0x0F1F'2F3F'0001'0203, 0x80FF'1011'0A0B'0C0D),
        vectorOf(0x00FF'00FF'FF00'FF00, 0x8000'0000'7FFF'FFFF),
        vectorOf(pairOf(0x7F80'0001, 0xFFC0'0000), pairOf(0x8000'0000, 0x0000'0000)),
        vectorOf(0x0000'0000'0000'0000, 0x8000'0000'0000'0000),
    };
    auto state = uint64_t { 0x9E37'79B9'7F4A'7C15 };
    auto const next = [&] {
        state = (state * 6'364'136'223'846'793'005) + 1'442'695'040'888'963'407;
        return state;
    };
    for ([[maybe_unused]] auto const index: std::views::iota(0, 12))
    {
        auto const low = next();
        vectors.push_back(vectorOf(low, next()));
    }
    return vectors;
}

/// The text of @p vector, for a failure's message.
[[nodiscard]] std::string show(V128 vector)
{
    return std::format("{:016x}:{:016x}", vector.lanes[1], vector.lanes[0]);
}

/// The float lane width of @p text's result: 4 for an f32x4 instruction, 8 for an f64x2 one, 0 for an integer
/// one.
[[nodiscard]] std::size_t floatLaneBytesOf(std::string_view text)
{
    if (text.starts_with("f32x4"))
        return 4U;
    if (text.starts_with("f64x2"))
        return 8U;
    return 0U;
}

/// Whether the @p bytes-byte lane @p index of @p vector is a NaN.
[[nodiscard]] bool isNanLane(V128 vector, std::size_t index, std::size_t bytes)
{
    if (bytes == 4)
    {
        auto const bits = static_cast<uint32_t>(vector.lanes[index / 2] >> (32U * (index % 2)));
        return (bits & 0x7F80'0000U) == 0x7F80'0000U && (bits & 0x007F'FFFFU) != 0;
    }
    auto const bits = vector.lanes[index];
    return (bits & uint64_t { 0x7FF0'0000'0000'0000 }) == uint64_t { 0x7FF0'0000'0000'0000 }
           && (bits & uint64_t { 0x000F'FFFF'FFFF'FFFF }) != 0;
}

/// Whether @p actual is @p expected: equal, but a NaN lane of a float result, where either is NaN, is any NaN
/// in Production mode (Wasm's NaN payloads are nondeterministic there) and the canonical NaN in Deterministic
/// mode, as the kernel's.
[[nodiscard]] bool matches(V128 actual, V128 expected, std::string_view text, ExecutionMode mode)
{
    auto const bytes = floatLaneBytesOf(text);
    if (bytes == 0 || mode == ExecutionMode::Deterministic)
        return actual == expected;
    for (auto const index: std::views::iota(std::size_t { 0 }, 16 / bytes))
    {
        if (isNanLane(actual, index, bytes) != isNanLane(expected, index, bytes))
            return false;
        if (!isNanLane(actual, index, bytes))
            continue;
        // Both NaN: take the actual lane's bits.
        auto const mask = bytes == 4 ? uint64_t { 0xFFFF'FFFF } << (32 * (index % 2)) : ~uint64_t { 0 };
        auto const word = bytes == 4 ? index / 2 : index;
        expected.lanes[word] = (expected.lanes[word] & ~mask) | (actual.lanes[word] & mask);
    }
    return actual == expected;
}

/// Every relaxed operator, in opcode order.
[[nodiscard]] std::vector<isoline::binary::Opcode> relaxedOpcodes()
{
    auto opcodes = std::vector<isoline::binary::Opcode> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, isoline::numerics::RelaxedOpcodeCount))
        opcodes.push_back(static_cast<isoline::binary::Opcode>(
            std::to_underlying(isoline::numerics::FirstRelaxedOpcode) + index));
    return opcodes;
}

/// The module of one function per relaxed operator, in opcode order, of v128 parameters.
[[nodiscard]] std::string relaxedModuleText()
{
    auto text = std::string { "(module" };
    for (auto const opcode: relaxedOpcodes())
    {
        auto const& info = isoline::binary::opcodeInfo(opcode);
        auto const operands = isoline::binary::signatureInfo(info.signature).paramKinds().size();
        auto params = std::string {};
        auto gets = std::string {};
        for (auto const operand: std::views::iota(std::size_t { 0 }, operands))
        {
            params += " v128";
            gets += std::format(" (local.get {})", operand);
        }
        text += std::format(" (func (param{}) (result v128){} {})", params, gets, info.text);
    }
    return text + ")";
}

/// SimdTierTable's tiers, and AVX2's and AVX-512 full's with AVX-VNNI, a feature beside the tiers (D25):
/// AVX2's selects the VEX row of relaxed_dot_i8x16_i7x16_add_s, which no tier does.
[[nodiscard]] std::vector<isoline::compiler::x86_64::SimdTierRow> relaxedTiers()
{
    using isoline::compiler::x86_64::SimdTierRow;
    auto tiers = std::vector<SimdTierRow> { SimdTierTable.begin(), SimdTierTable.end() };
    for (auto const& [name, below]: std::to_array<std::pair<std::string_view, std::string_view>>(
             { { "AVX2 with AVX-VNNI", "AVX2" }, { "AVX-512 full with AVX-VNNI", "AVX-512 full" } }))
    {
        auto const tier = std::ranges::find(SimdTierTable, below, &SimdTierRow::name);
        REQUIRE(tier != SimdTierTable.end());
        tiers.push_back(SimdTierRow {
            .name = name, .features = tier->features.with(isoline::compiler::machine::CpuFeature::AvxVnni) });
    }
    return tiers;
}

/// Every relaxed operator compiled for x86-64 in @p mode at every tier (relaxedTiers()) and run on the
/// operands, each result compared with the kernel of the choice @p choiceOf names at the tier.
/// @return How many calls were checked.
template <typename ChoiceOf>
uint64_t runRelaxed(ExecutionMode mode, ChoiceOf const& choiceOf)
{
    auto const vectors = relaxedOperands();
    auto checked = uint64_t { 0 };
    auto const modes = std::array { mode };
    auto const tiers = relaxedTiers();
    auto const runTier = [&](TierRun const& run) {
        for (auto const [codeIndex, opcode]: core::views::enumerate(relaxedOpcodes()))
        {
            auto const& info = isoline::binary::opcodeInfo(opcode);
            auto const choice = choiceOf(opcode, run.tier.features);
            INFO(info.text << ", choice " << static_cast<int>(choice));
            auto const operands = isoline::binary::signatureInfo(info.signature).paramKinds().size();
            for (auto const [first, a]: core::views::enumerate(vectors))
                for (auto const b: vectors)
                {
                    auto arguments = std::vector<V128> { a, b };
                    if (operands == 3)
                        arguments.push_back(
                            vectors[((static_cast<std::size_t>(first) * 5) + 2) % vectors.size()]);
                    arguments.resize(operands);
                    auto values = std::vector<Value>(arguments.begin(), arguments.end());
                    auto const result = run.instance.call(static_cast<uint32_t>(codeIndex), values);
                    REQUIRE(result.has_value());
                    auto const actual = std::get<V128>(result->front());
                    auto const expected = isoline::numerics::evaluateRelaxed(opcode, choice, arguments);
                    INFO(show(actual)
                         << " expected " << show(expected) << " of " << show(a) << " " << show(b));
                    CHECK(matches(actual, expected, info.text, mode));
                    ++checked;
                }
        }
    };
    atTiers(moduleOf(relaxedModuleText()), modes, runTier, {}, tiers);
    return checked;
}

} // namespace

TEST_CASE("X86_64Relaxed.productionRowsMatchTheirChoice")
{
    // D14: each (opcode, CpuFeatures) production row, executed at every SimdTierTable row (and AVX-VNNI's
    // beside AVX2 and AVX-512 full: relaxedTiers()), equals
    // evaluateRelaxed at the choice X64RelaxedChoiceTable records for the row the tier selects; every
    // tier's policy is normative (a static_assert of RelaxedChoices.hpp), and the tiers differ where the CPU
    // does: laneselect's under AVX, swizzle's, q15mulr's and the dot products' with SSSE3.
    using isoline::compiler::x86_64::x64RelaxedPolicy;
    auto const sse2 = x64RelaxedPolicy(CpuFeatures {});
    auto const ssse3 = x64RelaxedPolicy(SimdTierTable[1].features);
    CHECK(sse2.choiceOf(isoline::binary::Opcode::I8x16RelaxedSwizzle) == 0);
    CHECK(ssse3.choiceOf(isoline::binary::Opcode::I8x16RelaxedSwizzle) == 1);
    CHECK(sse2.choiceOf(isoline::binary::Opcode::I16x8RelaxedDotI8x16I7x16S) == 2);
    CHECK(ssse3.choiceOf(isoline::binary::Opcode::I16x8RelaxedDotI8x16I7x16S) == 1);
    for (auto const& tier: SimdTierTable)
    {
        INFO("tier " << tier.name);
        CHECK(isoline::numerics::checkNormative(x64RelaxedPolicy(tier.features)).has_value());
        for (auto const opcode: relaxedOpcodes())
            CHECK(isoline::compiler::x86_64::productionRowOf(opcode, tier.features).emitter.kind
                  != isoline::compiler::x86_64::EmitterKind::Unlowered);
    }
    auto const checked =
        runRelaxed(ExecutionMode::Production, [](isoline::binary::Opcode opcode, CpuFeatures features) {
            return isoline::compiler::x86_64::x64RelaxedChoiceOf(opcode, features);
        });
    CHECK(checked > 0);
}

TEST_CASE("X86_64Relaxed.choiceTableHoldsEveryProductionRow")
{
    // RelaxedChoices.hpp's static_assert at run time: X64RelaxedChoiceTable holds exactly the rows of a
    // relaxed operator's production operation (relaxedOpcodeOf()), in Selection.def's order; a row of any
    // other operation is of no relaxed operator.
    using isoline::compiler::x86_64::relaxedOpcodeOf;
    using isoline::compiler::x86_64::X64RelaxedChoiceTable;
    auto next = std::size_t { 0 };
    for (auto const& row: isoline::compiler::x86_64::SelectionTable)
    {
        if (!relaxedOpcodeOf(row))
            continue;
        REQUIRE(next < X64RelaxedChoiceTable.size());
        CHECK(X64RelaxedChoiceTable[next].row == row.row);
        ++next;
    }
    CHECK(next == X64RelaxedChoiceTable.size());
    auto const& add = isoline::compiler::x86_64::SelectionTable[static_cast<std::size_t>(
        isoline::compiler::x86_64::SelectionRowId::I32AddImmediate)];
    CHECK_FALSE(relaxedOpcodeOf(add).has_value());
    CHECK(relaxedOpcodeOf(
              isoline::compiler::x86_64::productionRowOf(isoline::binary::Opcode::I8x16RelaxedSwizzle, {}))
          == isoline::binary::Opcode::I8x16RelaxedSwizzle);
}

TEST_CASE("X86_64Relaxed.deterministicRowsMatchTheProfile")
{
    // D14: Deterministic mode computes the text's deterministic profile at every tier, the FMA tiers (AVX2
    // and AVX-512) and those without FMA alike: madd and nmadd unfused (the VectorFusedMultiplyAdd stub,
    // which Production mode's madd takes below FMA, is no Deterministic mode's, ruled 2026-12-09), laneselect
    // bit by bit, the dot products signed and saturating; the NaN lanes canonical.
    auto const deterministic = isoline::numerics::RelaxedChoicePolicy::deterministic();
    // Below FMA, Production mode's madd and nmadd are the stub's, fused (choice 0) as FMA's are.
    for (auto const opcode: { isoline::binary::Opcode::F32x4RelaxedMadd,
                              isoline::binary::Opcode::F32x4RelaxedNmadd,
                              isoline::binary::Opcode::F64x2RelaxedMadd,
                              isoline::binary::Opcode::F64x2RelaxedNmadd })
        for (auto const& tier: SimdTierTable)
        {
            INFO(isoline::binary::opcodeInfo(opcode).text << " at " << tier.name);
            auto const& row = isoline::compiler::x86_64::productionRowOf(opcode, tier.features);
            auto const fused = tier.features.contains(isoline::compiler::machine::CpuFeature::Fma);
            CHECK((row.emitter.kind == isoline::compiler::x86_64::EmitterKind::FusedMultiplyAddStub)
                  != fused);
            CHECK(isoline::compiler::x86_64::x64RelaxedChoiceOf(opcode, tier.features) == 0);
        }
    auto const checked = runRelaxed(ExecutionMode::Deterministic,
                                    [&](isoline::binary::Opcode opcode, CpuFeatures /*features*/) {
                                        return deterministic.choiceOf(opcode);
                                    });
    CHECK(checked > 0);
}
