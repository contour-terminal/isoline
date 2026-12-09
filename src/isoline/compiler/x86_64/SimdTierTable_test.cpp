// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <ranges>
#include <set>
#include <string_view>

#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>

using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::x86_64::SimdTierTable;

TEST_CASE("SimdTierTable.tiersAreCumulative")
{
    // D25's tiers below AVX-512, lowest first, each every feature of the one below and more (also
    // static_asserted): what a test masks the probe to, one tier at a time.
    REQUIRE(SimdTierTable.size() == 5);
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
    auto const& avx2 = SimdTierTable.back();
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
