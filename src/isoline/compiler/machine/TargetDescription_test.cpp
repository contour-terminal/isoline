// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <ranges>
#include <set>
#include <string_view>
#include <utility>

#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/ShufflePatterns.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>

using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatureCount;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::machine::CpuFeatureTable;
using isoline::compiler::machine::extendsOnly;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::compiler::machine::TargetDescription;

TEST_CASE("CpuFeatures.setOperations")
{
    constexpr auto None = CpuFeatures {};
    constexpr auto Rounding = None.with(CpuFeature::Sse41);
    constexpr auto Bits = Rounding.with(CpuFeature::Popcnt).with(CpuFeature::Lzcnt);
    static_assert(Rounding.contains(CpuFeature::Sse41) && !None.contains(CpuFeature::Sse41));
    for (auto const index: std::views::iota(std::size_t { 0 }, CpuFeatureCount))
    {
        auto const feature = static_cast<CpuFeature>(index);
        INFO("feature " << index);
        CHECK_FALSE(None.contains(feature));
        CHECK(None.with(feature).contains(feature));
        CHECK(None.with(feature).containsAll(None));
        CHECK(None.with(feature) == None.with(feature).with(feature));
        for (auto const other: std::views::iota(std::size_t { 0 }, CpuFeatureCount))
            if (other != index)
                CHECK_FALSE(None.with(feature).contains(static_cast<CpuFeature>(other)));
    }
    CHECK(Bits.containsAll(Rounding));
    CHECK_FALSE(Rounding.containsAll(Bits));
    CHECK(Bits.containsAll(Bits));
    CHECK(None.containsAll(None));
    CHECK(Bits != Rounding);
}

TEST_CASE("TargetDescription.equality")
{
    auto const base = TargetDescription { .architecture = Architecture::X64,
                                          .abi = OperatingSystemAbi::SystemV,
                                          .features = CpuFeatures {}.with(CpuFeature::Bmi1) };
    CHECK(base == base);
    auto architecture = base;
    architecture.architecture = Architecture::Arm64;
    CHECK(architecture != base);
    auto abi = base;
    abi.abi = OperatingSystemAbi::Apple;
    CHECK(abi != base);
    auto features = base;
    features.features = CpuFeatures {};
    CHECK(features != base);
}

TEST_CASE("TargetDescription.architectureSetEveryHoldsEachArchitecture")
{
    // every(), which the feature table's EveryTarget evaluates at compile time, at run time: each
    // ArchitectureTable row's architecture, and a set holding them all one by one is the same set.
    using isoline::compiler::machine::ArchitectureSet;
    using isoline::compiler::machine::ArchitectureTable;
    CHECK_FALSE(ArchitectureSet::every().empty());
    auto collected = ArchitectureSet {};
    for (auto const& row: ArchitectureTable)
    {
        CHECK(ArchitectureSet::every().contains(row.architecture));
        CHECK_FALSE(collected.contains(row.architecture));
        collected = collected.with(row.architecture);
    }
    CHECK(ArchitectureSet::every() == collected);
}

TEST_CASE("CpuFeatures.eachExtendsOneArchitecture")
{
    // x86-64's features, then arm64's: a set of one architecture's extends only it.
    for (auto const& row: CpuFeatureTable)
    {
        INFO("feature " << static_cast<int>(row.feature));
        auto const alone = CpuFeatures {}.with(row.feature);
        CHECK(extendsOnly(alone, row.architecture));
        auto const other = row.architecture == Architecture::X64 ? Architecture::Arm64 : Architecture::X64;
        CHECK_FALSE(extendsOnly(alone, other));
    }
    CHECK(CpuFeatureTable[static_cast<std::size_t>(CpuFeature::Cssc)].architecture == Architecture::Arm64);
    CHECK(extendsOnly(CpuFeatures {}, Architecture::X64));
    CHECK(extendsOnly(CpuFeatures {}, Architecture::Arm64));
    // featuresOf(): each architecture's rows, all of them and only them.
    for (auto const architecture: { Architecture::X64, Architecture::Arm64 })
    {
        auto const features = isoline::compiler::machine::featuresOf(architecture);
        CHECK(extendsOnly(features, architecture));
        for (auto const& row: CpuFeatureTable)
            CHECK(features.contains(row.feature) == (row.architecture == architecture));
    }
    CHECK(isoline::compiler::machine::featuresOf(Architecture::Arm64).contains(CpuFeature::Cssc));
}

TEST_CASE("CpuFeatures.tableIsComplete")
{
    // One row per CpuFeature, at its enumerator's index (also static_asserted), each named once. Features are
    // only ever appended: an artifact's identity hashes the set's bits (EngineIdentity::cpuFeatures), so a
    // feature inserted before another would move its bit. P5b appends SSSE3 and FMA after P5's and P21b's
    // rows (D10), the AVX-512 extensions after them (D25), and GFNI last (D29).
    constexpr auto Expected = std::to_array<std::pair<std::string_view, Architecture>>({
        { "SSE4.1", Architecture::X64 },       { "SSE4.2", Architecture::X64 },
        { "POPCNT", Architecture::X64 },       { "LZCNT", Architecture::X64 },
        { "BMI1", Architecture::X64 },         { "BMI2", Architecture::X64 },
        { "AVX", Architecture::X64 },          { "AVX2", Architecture::X64 },
        { "CSSC", Architecture::Arm64 },       { "LSE", Architecture::Arm64 },
        { "AVX512F", Architecture::X64 },      { "AVX512BW", Architecture::X64 },
        { "AVX512VL", Architecture::X64 },     { "AVX-VNNI", Architecture::X64 },
        { "SSSE3", Architecture::X64 },        { "FMA", Architecture::X64 },
        { "AVX512DQ", Architecture::X64 },     { "AVX512VBMI", Architecture::X64 },
        { "AVX512BITALG", Architecture::X64 }, { "AVX512VNNI", Architecture::X64 },
        { "GFNI", Architecture::X64 },
    });
    CHECK(CpuFeatureTable.size() == CpuFeatureCount);
    REQUIRE(CpuFeatureTable.size() == Expected.size());
    auto names = std::set<std::string_view> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, CpuFeatureTable.size()))
    {
        auto const& row = CpuFeatureTable[index];
        INFO("feature " << index << ", expected " << Expected[index].first);
        CHECK(static_cast<std::size_t>(row.feature) == index);
        CHECK(row.name == Expected[index].first);
        CHECK(row.architecture == Expected[index].second);
        CHECK(names.insert(row.name).second);
    }
    // A CpuFeatures set holds every feature: one bit each in its uint32_t.
    CHECK(CpuFeatureCount <= 32);
}

TEST_CASE("CpuFeatures.readByLoweringIsWhatSelectionRequires")
{
    // A feature is Read exactly when some target's selection row requires it (isoline#108): no lowering reads
    // a feature but through a row's Requires set (D3), so this is the whole of what generated code depends
    // on. A lowering that starts reading a feature flips its row in CpuFeatureTable in the same commit, or
    // this fails; a row left Read that nothing requires keeps artifacts apart for no code difference.
    auto required = CpuFeatures {};
    auto const add = [&](CpuFeatures requirement) {
        for (auto const& row: isoline::compiler::machine::CpuFeatureTable)
            if (requirement.contains(row.feature))
                required = required.with(row.feature);
    };
    for (auto const& row: isoline::compiler::x86_64::SelectionTable)
        add(row.requirement);
    // i8x16.shuffle's row selects among ShufflePatternTable's rows by their own Requires sets (D12).
    for (auto const& row: isoline::compiler::x86_64::ShufflePatternTable)
        add(row.requirement);
    for (auto const& row: isoline::compiler::arm64::SelectionTable)
        add(row.requirement);
    auto every = CpuFeatures {};
    for (auto const& row: isoline::compiler::machine::CpuFeatureTable)
        every = every.with(row.feature);
    for (auto const& row: isoline::compiler::machine::CpuFeatureTable)
    {
        // Per feature, so a failure names the row to flip.
        CAPTURE(row.name);
        CHECK(isoline::compiler::machine::readByLowering(every).contains(row.feature)
              == required.contains(row.feature));
    }
    // The SIMD tiers' features no row requires yet are unread (AVX-VNNI: no row takes its VEX form); SSE4.1,
    // LSE, those of the AVX-512 rows (F, VL, DQ, BW, VBMI, BITALG, VNNI: P5b Task 23b), GFNI's (D29), and
    // SSSE3, AVX2 and FMA (P5b Task 23's shuffles, splats and relaxed rows) are read.
    CHECK_FALSE(required.contains(CpuFeature::AvxVnni));
    for (auto const feature: { CpuFeature::Avx512Bw,
                               CpuFeature::Avx512Vbmi,
                               CpuFeature::Avx512Vnni,
                               CpuFeature::Avx512Bitalg,
                               CpuFeature::Avx512Dq,
                               CpuFeature::Gfni })
    {
        CAPTURE(std::to_underlying(feature));
        CHECK(required.contains(feature));
    }
    CHECK(required.contains(CpuFeature::Sse41));
    CHECK(required.contains(CpuFeature::Lse));
    CHECK(required.contains(CpuFeature::Avx512F));
    CHECK(required.contains(CpuFeature::Avx512Vl));
    CHECK(required.contains(CpuFeature::Ssse3));
    CHECK(required.contains(CpuFeature::Avx2));
    CHECK(required.contains(CpuFeature::Fma));
}

TEST_CASE("CpuFeatures.implicationsAreClosed")
{
    // D25: CpuFeatureImplicationTable is closed. Whatever a feature implies, it implies what that implies in
    // turn (so one look at a feature's row is enough), each AVX-512 extension implies AVX-512 Foundation, and
    // every SIMD tier, masked to by the tests, the fuzz campaign and the benchmarks, is consistent: a masked
    // tier never holds a feature without what it implies.
    using isoline::compiler::machine::CpuFeatureImplicationTable;
    using isoline::compiler::machine::impliedBy;
    using isoline::compiler::machine::missingImplications;
    for (auto const& row: CpuFeatureImplicationTable)
        for (auto const& feature: isoline::compiler::machine::CpuFeatureTable)
            if (row.implies.contains(feature.feature))
            {
                CAPTURE(feature.name);
                CHECK(row.implies.containsAll(impliedBy(feature.feature)));
            }
    for (auto const feature: { CpuFeature::Avx512Bw,
                               CpuFeature::Avx512Vl,
                               CpuFeature::Avx512Dq,
                               CpuFeature::Avx512Vbmi,
                               CpuFeature::Avx512Bitalg,
                               CpuFeature::Avx512Vnni })
    {
        CAPTURE(std::to_underlying(feature));
        CHECK(impliedBy(feature) == CpuFeatures {}.with(CpuFeature::Avx512F));
    }
    CHECK(impliedBy(CpuFeature::Avx2) == CpuFeatures {}.with(CpuFeature::Avx));
    CHECK(impliedBy(CpuFeature::Avx512F) == CpuFeatures {});
    // D29: GFNI's legacy form is SSE's; its VEX and EVEX forms' AVX or AVX-512 VL is the row's to require.
    CHECK(impliedBy(CpuFeature::Gfni) == CpuFeatures {});
    for (auto const& tier: isoline::compiler::x86_64::SimdTierTable)
    {
        CAPTURE(tier.name);
        CHECK(missingImplications(tier.features) == CpuFeatures {});
    }
    // A set without what its features imply is missing exactly that.
    CHECK(missingImplications(CpuFeatures {}.with(CpuFeature::Avx512Vl))
          == CpuFeatures {}.with(CpuFeature::Avx512F));
    CHECK(missingImplications(CpuFeatures {}.with(CpuFeature::Avx512Vl).with(CpuFeature::Avx512F))
          == CpuFeatures {});
}
