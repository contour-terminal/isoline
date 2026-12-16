// SPDX-License-Identifier: Apache-2.0
// x86-64's SIMD code at the edges of its tiers: a fallback of a lower tier emitted in VEX where the target
// has AVX but not the feature of the row above it (FMA3's fused multiply-add on a CPU of AVX alone, as Sandy
// Bridge is; SSSE3's pshufb on a feature set that names AVX alone), a select of two vectors whose condition
// is a comparison, and a host call of more vector arguments than the internal convention's registers.
// Executed where the host runs x86-64 code and has the features; compiled otherwise.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/compiler/x86_64/testing/SimdLowering.hpp>
#include <isoline/compiler/x86_64/testing/SimdTiers.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::x86_64::SelectionRowId;
using isoline::compiler::x86_64::SimdTierRow;
using isoline::compiler::x86_64::testing::atTiers;
using isoline::compiler::x86_64::testing::BothModes;
using isoline::compiler::x86_64::testing::namesOf;
using isoline::compiler::x86_64::testing::selectOf;
using isoline::compiler::x86_64::testing::simdSelection;
using isoline::compiler::x86_64::testing::TierRun;
using isoline::execution::testing::moduleOf;
using isoline::runtime::V128;
using isoline::runtime::Value;

namespace
{

/// SSE4.2's tier and AVX, without FMA3 or AVX2: Sandy Bridge's and Ivy Bridge's features.
constexpr auto AvxWithoutFma = SimdTierRow {
    .name = "AVX without FMA",
    .features = CpuFeatures {}
                    .with(CpuFeature::Ssse3)
                    .with(CpuFeature::Sse41)
                    .with(CpuFeature::Sse42)
                    .with(CpuFeature::Avx),
};

/// AVX alone, without SSSE3 below it: no CPU's, but a feature set a target may be described by.
constexpr auto AvxAlone =
    SimdTierRow { .name = "AVX alone", .features = CpuFeatures {}.with(CpuFeature::Avx) };

/// The module of @p wat, encoded (it must compile).
[[nodiscard]] std::vector<std::byte> bytesOf(std::string_view wat)
{
    auto bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// The vector of the four singles @p lanes.
[[nodiscard]] V128 singles(std::array<float, 4> lanes) noexcept
{
    auto const bits = [&](std::size_t lane) {
        return uint64_t { std::bit_cast<uint32_t>(lanes[lane]) };
    };
    return V128 { .lanes = { bits(0) | (bits(1) << 32U), bits(2) | (bits(3) << 32U) } };
}

/// The vector of the sixteen bytes @p bytes, byte 0 the lowest.
[[nodiscard]] V128 bytesVector(std::array<uint8_t, 16> const& bytes) noexcept
{
    auto result = V128 {};
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
        result.lanes[index / 8] |= uint64_t { bytes[index] } << (8U * (index % 8));
    return result;
}

/// The one V128 result of @p run's call of function @p index with @p arguments.
[[nodiscard]] V128 vectorOf(TierRun const& run, uint32_t index, std::vector<Value> const& arguments)
{
    auto const results = run.instance.call(index, arguments);
    REQUIRE(results.has_value());
    REQUIRE(results->size() == 1);
    return std::get<V128>(results->front());
}

} // namespace

TEST_CASE("X86_64Simd.fusedMultiplyAddStubJoinsItsHalvesInVex")
{
    // f32x4.relaxed_madd without FMA3: the VectorFusedMultiplyAdd stub per 64-bit half, the halves joined
    // back by vpunpcklqdq, as the function is VEX code (D10).
    constexpr auto Text =
        std::string_view { "(module (func (param v128 v128 v128) (result v128)"
                           " (f32x4.relaxed_madd (local.get 0) (local.get 1) (local.get 2))))" };
    auto options = simdSelection(AvxWithoutFma.features);
    options.translation.mode = isoline::runtime::ExecutionMode::Production;
    auto const selected = selectOf(bytesOf(Text), options);
    CHECK(selected->statistics.hitsOf(SelectionRowId::FusedMultiplyAddF32x4) == 1);
    auto const names = namesOf(*selected->function);
    CHECK(std::ranges::contains(names, std::string_view { "VpunpcklqdqRRR" }));
    CHECK_FALSE(std::ranges::contains(names, std::string_view { "PunpcklqdqRR" }));
    auto const tiers = std::to_array({ AvxWithoutFma });
    atTiers(
        moduleOf(Text),
        BothModes,
        [](TierRun const& run) {
            auto const arguments = std::vector<Value> { singles({ 1.0F, 2.0F, -3.0F, 0.5F }),
                                                        singles({ 4.0F, 0.25F, 2.0F, 8.0F }),
                                                        singles({ 0.5F, 1.0F, 1.0F, -4.0F }) };
            CHECK(vectorOf(run, 0, arguments) == singles({ 4.5F, 1.5F, -5.0F, 0.0F }));
        },
        {},
        tiers);
}

TEST_CASE("X86_64Simd.shuffleOfWordsInsertsInVex")
{
    // i8x16.shuffle without SSSE3's pshufb: SSE2's fallback, each word extracted and inserted, its insert
    // vpinsrw where the feature set names AVX.
    constexpr auto Text = std::string_view {
        "(module (func (param v128 v128) (result v128)"
        " (i8x16.shuffle 15 14 13 12 11 10 9 8 23 22 21 20 19 18 17 16 (local.get 0) (local.get 1))))"
    };
    auto const selected = selectOf(bytesOf(Text), simdSelection(AvxAlone.features));
    auto const names = namesOf(*selected->function);
    CHECK(std::ranges::contains(names, std::string_view { "VpinsrwRRRI" }));
    CHECK_FALSE(std::ranges::contains(names, std::string_view { "PinsrwRRI" }));
    auto const tiers = std::to_array({ AvxAlone });
    atTiers(
        moduleOf(Text),
        BothModes,
        [](TierRun const& run) {
            auto first = std::array<uint8_t, 16> {};
            auto second = std::array<uint8_t, 16> {};
            for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
            {
                first[index] = static_cast<uint8_t>(index);
                second[index] = static_cast<uint8_t>(0x80 + index);
            }
            auto const expected =
                bytesVector({ 15, 14, 13, 12, 11, 10, 9, 8, 0x87, 0x86, 0x85, 0x84, 0x83, 0x82, 0x81, 0x80 });
            CHECK(vectorOf(run, 0, { bytesVector(first), bytesVector(second) }) == expected);
        },
        {},
        tiers);
}

TEST_CASE("X86_64Simd.selectOfVectorsByAComparison")
{
    // select of two vectors whose condition is an i32.lt_s the select folds (CompareIntoSelect): the
    // comparison's flags pick the first where it holds, the second where not, at every tier.
    constexpr auto Text =
        std::string_view { "(module (func (param v128 v128 i32) (result v128)"
                           " (select (local.get 0) (local.get 1) (i32.lt_s (local.get 2) (i32.const 7)))))" };
    auto const selected = selectOf(bytesOf(Text), simdSelection({}));
    CHECK(selected->statistics.hitsOf(SelectionRowId::SelectCompare) == 1);
    atTiers(moduleOf(Text), BothModes, [](TierRun const& run) {
        auto const first = V128 { .lanes = { 0x0123'4567'89AB'CDEFU, 0xFEDC'BA98'7654'3210U } };
        auto const second = V128 { .lanes = { 0x1111'2222'3333'4444U, 0x5555'6666'7777'8888U } };
        for (auto const& [value, chosen]: std::to_array<std::pair<int32_t, V128>>(
                 { { 6, first }, { 7, second }, { -9, first }, { 70, second } }))
        {
            INFO("i32 " << value);
            CHECK(vectorOf(run, 0, { first, second, isoline::runtime::I32 { static_cast<uint32_t>(value) } })
                  == chosen);
        }
    });
}

TEST_CASE("X86_64Simd.vectorArgumentsPastTheRegistersEnterOnTheStack")
{
    // A host call of a function of more v128 parameters than the internal convention's eight XMM argument
    // registers: the entry adapter copies each of the rest whole onto the stack (its cell's two words,
    // through xmm15), so that each parameter reads back as the host passed it, at every tier.
    constexpr auto Parameters = std::size_t { 11 };
    auto params = std::string {};
    for ([[maybe_unused]] auto const parameter: std::views::iota(std::size_t { 0 }, Parameters))
        params += " v128";
    auto text = std::string { "(module" };
    for (auto const parameter: std::views::iota(std::size_t { 0 }, Parameters))
        text += std::format(" (func (param{}) (result v128) (local.get {}))", params, parameter);
    text += ')';
    atTiers(moduleOf(text), BothModes, [&](TierRun const& run) {
        auto arguments = std::vector<Value> {};
        for (auto const parameter: std::views::iota(uint64_t { 0 }, uint64_t { Parameters }))
            arguments.emplace_back(V128 {
                .lanes = { 0x0101'0101'0101'0101U * (parameter + 1), 0xF0E0'D0C0'B0A0'9080U + parameter } });
        for (auto const parameter: std::views::iota(uint32_t { 0 }, uint32_t { Parameters }))
        {
            INFO("parameter " << parameter);
            CHECK(vectorOf(run, parameter, arguments) == std::get<V128>(arguments[parameter]));
        }
    });
}
