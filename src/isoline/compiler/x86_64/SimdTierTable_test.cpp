// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/HostTarget.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>

using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::x86_64::SimdTierTable;

TEST_CASE("SimdTierTable.tiersAreCumulative")
{
    // D25's tiers, lowest first, each every feature of the one below and more (also static_asserted): what a
    // test masks the probe to, one tier at a time.
    REQUIRE(SimdTierTable.size() == 7);
    CHECK(SimdTierTable.front().name == "SSE2");
    CHECK(SimdTierTable.front().features == CpuFeatures {});
    auto names = std::set<std::string_view> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, SimdTierTable.size()))
    {
        auto const& tier = SimdTierTable[index];
        INFO(tier.name);
        CHECK(names.insert(tier.name).second);
        CHECK(isoline::compiler::machine::extendsOnly(tier.features, Architecture::X64));
        if (index > 0)
        {
            CHECK(tier.features.containsAll(SimdTierTable[index - 1].features));
            CHECK(tier.features != SimdTierTable[index - 1].features);
        }
        // The scalar features are no tier's: their baseline rows run under every one.
        for (auto const scalar: { CpuFeature::Popcnt, CpuFeature::Lzcnt, CpuFeature::Bmi1, CpuFeature::Bmi2 })
            CHECK_FALSE(tier.features.contains(scalar));
    }
    // AVX2's tier carries AVX and FMA with it: FMA's rows are VEX rows, and no AVX2 CPU lacks either.
    auto const& avx2 = SimdTierTable[4];
    CHECK(avx2.name == "AVX2");
    CHECK(avx2.features
          == CpuFeatures {}
                 .with(CpuFeature::Ssse3)
                 .with(CpuFeature::Sse41)
                 .with(CpuFeature::Sse42)
                 .with(CpuFeature::Avx)
                 .with(CpuFeature::Avx2)
                 .with(CpuFeature::Fma));
}

TEST_CASE("SimdTierTable.avx512TiersAreD25s")
{
    // AVX-512 is F, VL, BW and DQ over AVX2's tier; AVX-512 full adds VBMI, BITALG and VNNI. AVX-VNNI, a VEX
    // feature beside them, is no tier's.
    REQUIRE(SimdTierTable.size() == 7);
    auto const& avx2 = SimdTierTable[4];
    auto const& avx512 = SimdTierTable[5];
    auto const& full = SimdTierTable[6];
    CHECK(avx512.name == "AVX-512");
    CHECK(full.name == "AVX-512 full");
    CHECK(avx512.features
          == avx2.features.with(CpuFeature::Avx512F)
                 .with(CpuFeature::Avx512Vl)
                 .with(CpuFeature::Avx512Bw)
                 .with(CpuFeature::Avx512Dq));
    CHECK(full.features
          == avx512.features.with(CpuFeature::Avx512Vbmi)
                 .with(CpuFeature::Avx512Bitalg)
                 .with(CpuFeature::Avx512Vnni));
    for (auto const& tier: SimdTierTable)
        CHECK_FALSE(tier.features.contains(CpuFeature::AvxVnni));
    // A tier a host lacks is named by what it lacks.
    CHECK(isoline::compiler::x86_64::missingFeaturesOf(full, avx512.features)
          == CpuFeatures {}
                 .with(CpuFeature::Avx512Vbmi)
                 .with(CpuFeature::Avx512Bitalg)
                 .with(CpuFeature::Avx512Vnni));
    CHECK(isoline::compiler::x86_64::namesOf(
              isoline::compiler::x86_64::missingFeaturesOf(full, avx512.features))
          == "AVX512VBMI, AVX512BITALG, AVX512VNNI");
    CHECK(isoline::compiler::x86_64::missingFeaturesOf(avx2, full.features) == CpuFeatures {});
}

TEST_CASE("SimdTierTable.hostRunsEachTierOrSkipsNamingWhatItLacks", "[simd]")
{
    // D27: an executed test runs each tier the host has and skips each it lacks, naming the missing features
    // and counting the skips. The AVX-512 tiers run on the reference machine (Zen 5) and under Intel SDE
    // (`sde64 -icx`); a host without AVX-512, or one that is no x86-64, skips them here.
    if (isoline::HostArchitecture != Architecture::X64)
        SKIP("every tier is x86-64's; this host is no x86-64");
    auto const host = isoline::execution::HostCpuFeatureProbe {}.features();
    auto skipped = std::vector<std::string> {};
    for (auto const& tier: SimdTierTable)
    {
        auto const missing = isoline::compiler::x86_64::missingFeaturesOf(tier, host);
        if (missing != CpuFeatures {})
            skipped.push_back(std::string { tier.name } + " (missing "
                              + isoline::compiler::x86_64::namesOf(missing) + ")");
        else
            CHECK(host.containsAll(tier.features));
    }
    if (!skipped.empty())
    {
        auto text = std::to_string(skipped.size()) + " of " + std::to_string(SimdTierTable.size())
                    + " tiers skipped:";
        for (auto const& tier: skipped)
            text += " " + tier + ";";
        SKIP(text);
    }
}
