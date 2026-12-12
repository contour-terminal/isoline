// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's SIMD tiers (P5b D25): the CPU feature sets the tests, the fuzz campaign and the benchmarks mask
// the probe to, so that each tier's selection rows run, and are measured, on a host that has more. One row
// per tier, lowest first, each holding every feature of the tiers below it. Selection never reads it: a row
// applies by its own Requires set (Selection.def), whatever tier that set falls in. Only SIMD features take
// part; the scalar ones (POPCNT, LZCNT, BMI1, BMI2) are left out of every tier, so their baseline rows run
// too.

#include <algorithm>
#include <array>
#include <cstddef>
#include <ranges>
#include <string>
#include <string_view>

#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::compiler::x86_64
{

/// One SIMD tier: what the probe is masked to for it.
struct SimdTierRow
{
    std::string_view name;            ///< The tier, as a test or a ledger names it.
    machine::CpuFeatures features {}; ///< Its features, those of every tier below it included.
};

/// Every x86-64 SIMD tier, lowest first: SSE2 (the baseline, no feature), SSSE3, SSE4.1, SSE4.2, AVX2 with
/// AVX and FMA, AVX-512 (F, VL, BW and DQ: the x86-64-v4 set but for CD, which no row reads) and AVX-512 full
/// (VBMI, BITALG and VNNI besides). AVX-VNNI is no tier's: a VEX feature beside them (D25).
inline constexpr auto SimdTierTable = [] {
    using enum machine::CpuFeature;
    constexpr auto Sse2 = machine::CpuFeatures {};
    constexpr auto Ssse3Tier = Sse2.with(Ssse3);
    constexpr auto Sse41Tier = Ssse3Tier.with(Sse41);
    constexpr auto Sse42Tier = Sse41Tier.with(Sse42);
    constexpr auto Avx2Tier = Sse42Tier.with(Avx).with(Avx2).with(Fma);
    constexpr auto Avx512Tier = Avx2Tier.with(Avx512F).with(Avx512Vl).with(Avx512Bw).with(Avx512Dq);
    constexpr auto Avx512FullTier = Avx512Tier.with(Avx512Vbmi).with(Avx512Bitalg).with(Avx512Vnni);
    // Positional rows: MSVC refuses designated initializers in a braced list within a lambda.
    return std::to_array<SimdTierRow>({
        { "SSE2", Sse2 },
        { "SSSE3", Ssse3Tier },
        { "SSE4.1", Sse41Tier },
        { "SSE4.2", Sse42Tier },
        { "AVX2", Avx2Tier },
        { "AVX-512", Avx512Tier },
        { "AVX-512 full", Avx512FullTier },
    });
}();

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 1 }, SimdTierTable.size()))
        {
            auto const& lower = SimdTierTable[index - 1];
            auto const& tier = SimdTierTable[index];
            if (!tier.features.containsAll(lower.features) || tier.features == lower.features
                || std::ranges::contains(
                    SimdTierTable | std::views::take(index), tier.name, &SimdTierRow::name))
                return false;
        }
        return std::ranges::all_of(SimdTierTable, [](SimdTierRow const& tier) {
            return machine::extendsOnly(tier.features, machine::Architecture::X64)
                   && machine::missingImplications(tier.features) == machine::CpuFeatures {};
        });
    }(),
    "SimdTierTable must hold consistent x86-64 tiers, each named once and adding a feature to every one "
    "below "
    "it");

/// The features of @p tier that @p host lacks: none where the host runs the tier's code; otherwise what an
/// executed test that skips the tier names (D27).
/// @param tier The tier.
/// @param host The host's features (a probe's).
/// @return The tier's features missing from @p host.
[[nodiscard]] constexpr machine::CpuFeatures missingFeaturesOf(SimdTierRow const& tier,
                                                               machine::CpuFeatures host) noexcept
{
    return tier.features.without(host);
}

/// @p features by name, comma-separated in enumerator order (`AVX512F, AVX512VL`): what a skipped tier
/// names.
/// @param features The features.
/// @return Their CpuFeatureTable names.
[[nodiscard]] inline std::string namesOf(machine::CpuFeatures features)
{
    auto names = std::string {};
    for (auto const& row: machine::CpuFeatureTable)
        if (features.contains(row.feature))
        {
            if (!names.empty())
                names += ", ";
            names += row.name;
        }
    return names;
}

} // namespace isoline::compiler::x86_64
