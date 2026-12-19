// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <expected>
#include <optional>
#include <string_view>
#include <utility>

#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/execution/CpuFeatureCap.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>

using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::machine::featuresOf;
using isoline::execution::CappedCpuFeatureProbe;
using isoline::execution::cappedFeaturesOf;
using isoline::execution::CpuFeatureCap;
using isoline::execution::CpuFeatureCapError;
using isoline::execution::cpuFeatureCapInForce;
using isoline::execution::cpuFeatureCapNamed;
using isoline::execution::cpuFeatureCapRefusal;
using isoline::execution::CpuFeatureCapTable;
using isoline::execution::environmentValueOf;
using isoline::execution::HostCpuFeatureProbe;
using isoline::execution::ICpuFeatureProbe;
using isoline::execution::UncappedHostCpuFeatureProbe;

namespace
{

/// A CPU of chosen features.
class FakeProbe final: public ICpuFeatureProbe
{
  public:
    explicit FakeProbe(CpuFeatures features) noexcept: _features { features } {}

    [[nodiscard]] CpuFeatures features() const noexcept override { return _features; }

  private:
    CpuFeatures _features;
};

/// Every feature of both architectures: a CPU no cap leaves whole.
constexpr auto Everything = [] {
    auto features = CpuFeatures {};
    for (auto const& row: isoline::compiler::machine::CpuFeatureTable)
        features = features.with(row.feature);
    return features;
}();

/// AVX-512 F, VL, BW and DQ: the AVX-512 tier beyond the AVX2 one.
constexpr auto Avx512Base = CpuFeatures {}
                                .with(CpuFeature::Avx512F)
                                .with(CpuFeature::Avx512Bw)
                                .with(CpuFeature::Avx512Vl)
                                .with(CpuFeature::Avx512Dq);

/// VBMI, BITALG and VNNI: the AVX-512 full tier beyond the AVX-512 one.
constexpr auto Avx512Extensions =
    CpuFeatures {}.with(CpuFeature::Avx512Vbmi).with(CpuFeature::Avx512Bitalg).with(CpuFeature::Avx512Vnni);

/// AVX-512 and AVX-VNNI: what a Zen 5 has beyond GitHub's hosted x64 runners.
constexpr auto BeyondHosted = Avx512Base.with(Avx512Extensions).with(CpuFeature::AvxVnni);

/// GFNI: no SIMD tier holds it (its byte-shift rows, P5b D29, are selected beside the tiers), so every cap
/// masks it.
constexpr auto Untiered = CpuFeatures {}.with(CpuFeature::Gfni);

/// What cpuFeatureCapNamed() answers for a name it knows, or for no name: @p cap.
[[nodiscard]] std::expected<std::optional<CpuFeatureCap>, CpuFeatureCapError> named(
    std::optional<CpuFeatureCap> cap)
{
    return cap;
}

} // namespace

TEST_CASE("CpuFeatureCap.rowsAreTheHostedTiers")
{
    using enum CpuFeature;
    auto const x64 = featuresOf(Architecture::X64);
    auto const arm64 = featuresOf(Architecture::Arm64);
    // The x86-64 part of each cap, by the psABI level its tier belongs to.
    auto const expected = std::to_array<std::pair<CpuFeatureCap, CpuFeatures>>({
        { CpuFeatureCap::Baseline, CpuFeatures {} },
        { CpuFeatureCap::Ssse3, CpuFeatures {}.with(Ssse3) },
        { CpuFeatureCap::Sse41, CpuFeatures {}.with(Ssse3).with(Sse41) },
        { CpuFeatureCap::Sse42, CpuFeatures {}.with(Ssse3).with(Sse41).with(Sse42).with(Popcnt) },
        { CpuFeatureCap::Avx2, x64.without(BeyondHosted).without(Untiered) },
        { CpuFeatureCap::Avx512, x64.without(BeyondHosted).without(Untiered).with(Avx512Base) },
        { CpuFeatureCap::Avx512Full,
          x64.without(BeyondHosted).without(Untiered).with(Avx512Base).with(Avx512Extensions) },
    });
    REQUIRE(expected.size() == CpuFeatureCapTable.size());
    for (auto const& [cap, x64Part]: expected)
    {
        auto const& row = CpuFeatureCapTable[std::to_underlying(cap)];
        CAPTURE(row.name);
        CHECK(row.keeps.without(arm64) == x64Part);
        // An x86-64 cap leaves an arm64 host whole; the baseline caps it too.
        CHECK(row.keeps.containsAll(arm64) == (cap != CpuFeatureCap::Baseline));
    }
    // The SSE and AVX2 caps are SimdTierTable's tiers, plus scalar features alone.
    for (auto const& tier: isoline::compiler::x86_64::SimdTierTable)
    {
        auto const named = std::ranges::find_if(CpuFeatureCapTable, [&](auto const& row) {
            return row.keeps.without(arm64).without(
                       CpuFeatures {}.with(Popcnt).with(Lzcnt).with(Bmi1).with(Bmi2))
                   == tier.features;
        });
        CAPTURE(tier.name);
        CHECK(named != CpuFeatureCapTable.end());
    }
}

TEST_CASE("CpuFeatureCap.capsAProbe")
{
    // Every cap of a CPU with everything is the cap's own set; of a CPU with less, the features both have.
    auto const everything = FakeProbe { Everything };
    auto const sse = FakeProbe { CpuFeatures {}.with(CpuFeature::Sse41).with(CpuFeature::Lse) };
    for (auto const& row: CpuFeatureCapTable)
    {
        CAPTURE(row.name);
        CHECK(CappedCpuFeatureProbe { everything, row.cap }.features() == row.keeps);
        auto const capped = CappedCpuFeatureProbe { sse, row.cap }.features();
        CHECK(sse.features().containsAll(capped));
        CHECK(capped == sse.features().without(sse.features().without(row.keeps)));
    }
    CHECK(CappedCpuFeatureProbe { everything, std::nullopt }.features() == Everything);
    CHECK(CappedCpuFeatureProbe { sse, CpuFeatureCap::Ssse3 }.features()
          == CpuFeatures {}.with(CpuFeature::Lse));
    CHECK(CappedCpuFeatureProbe { sse, CpuFeatureCap::Baseline }.features() == CpuFeatures {});
    // A Zen 5 capped to AVX2 is a hosted runner: no AVX-512, no AVX-VNNI, and the rest kept but GFNI, which
    // no tier holds yet.
    auto const zen5 = featuresOf(Architecture::X64);
    CHECK(cappedFeaturesOf(zen5, CpuFeatureCap::Avx2) == zen5.without(BeyondHosted).without(Untiered));
}

TEST_CASE("CpuFeatureCap.capAboveTheCpuIsFound")
{
    using enum CpuFeature;
    auto const x64 = featuresOf(Architecture::X64);
    auto const arm64 = featuresOf(Architecture::Arm64);
    auto const hosted = x64.without(BeyondHosted);
    auto const icelake = hosted.with(Avx512Base);
    // Each CPU and the highest cap it reaches: a Zen 5 every one, a hosted runner AVX2, an AVX-512 CPU
    // without the full tier's extensions AVX-512, and an arm64 CPU, with no x86-64 feature, the baseline.
    auto const cpus = std::to_array<std::pair<CpuFeatures, CpuFeatureCap>>({
        { x64, CpuFeatureCap::Avx512Full },
        { hosted, CpuFeatureCap::Avx2 },
        { icelake, CpuFeatureCap::Avx512 },
        { CpuFeatures {}.with(Ssse3).with(Sse41), CpuFeatureCap::Sse41 },
        { arm64, CpuFeatureCap::Baseline },
        { CpuFeatures {}, CpuFeatureCap::Baseline },
    });
    for (auto const& [cpu, highest]: cpus)
    {
        CAPTURE(isoline::compiler::x86_64::namesOf(cpu));
        CHECK(isoline::execution::highestX64CapOf(cpu) == highest);
        for (auto const& row: CpuFeatureCapTable)
        {
            CAPTURE(row.name);
            auto const missing = isoline::execution::x64FeaturesMissingFor(cpu, row.cap);
            CHECK((missing == CpuFeatures {}) == (row.cap <= highest));
            CHECK(x64.containsAll(missing));
            CHECK(cpu.without(missing) == cpu);
        }
    }
    // A hosted runner asked for AVX-512 lacks exactly the AVX-512 tier's features.
    CHECK(isoline::execution::x64FeaturesMissingFor(hosted, CpuFeatureCap::Avx512) == Avx512Base);
    CHECK(isoline::execution::x64FeaturesMissingFor(icelake, CpuFeatureCap::Avx512Full) == Avx512Extensions);
}

TEST_CASE("CpuFeatureCap.namedByTheEnvironment")
{
    SECTION("unset or empty: no cap")
    {
        CHECK(cpuFeatureCapNamed(std::nullopt) == named(std::nullopt));
        CHECK(cpuFeatureCapNamed(std::string_view {}) == named(std::nullopt));
    }
    SECTION("each row by its name")
    {
        for (auto const& row: CpuFeatureCapTable)
        {
            CAPTURE(row.name);
            CHECK(cpuFeatureCapNamed(row.name) == named(row.cap));
        }
        CHECK(cpuFeatureCapNamed("avx2") == named(CpuFeatureCap::Avx2));
        CHECK(cpuFeatureCapNamed("avx512-full") == named(CpuFeatureCap::Avx512Full));
        CHECK(cpuFeatureCapNamed("sse4.2") == named(CpuFeatureCap::Sse42));
        CHECK(cpuFeatureCapNamed("baseline") == named(CpuFeatureCap::Baseline));
    }
    SECTION("an unknown name is refused, naming every cap")
    {
        for (auto const name: { "avx512f", "AVX2", "sse4", " avx2", "avx2 " })
        {
            CAPTURE(name);
            CHECK(cpuFeatureCapNamed(name) == std::unexpected { CpuFeatureCapError::UnknownName });
        }
        CHECK(cpuFeatureCapRefusal("avx512f")
              == "ISOLINE_CPU_FEATURE_CAP=avx512f names no CPU feature cap; the caps are baseline, ssse3, "
                 "sse4.1, sse4.2, avx2, avx512, avx512-full (src/isoline/execution/CpuFeatureCap.hpp)");
    }
}

TEST_CASE("CpuFeatureCap.readFromAnEnvironmentBlock")
{
    auto const block = std::to_array<char const*>({ "PATH=/bin",
                                                    "ISOLINE_CPU_FEATURE_CAPX=baseline",
                                                    "ISOLINE_CPU_FEATURE_CAP=sse4.2",
                                                    "EMPTY=",
                                                    nullptr });
    CHECK(environmentValueOf(block.data(), "ISOLINE_CPU_FEATURE_CAP")
          == std::optional<std::string_view> { "sse4.2" });
    CHECK(environmentValueOf(block.data(), "PATH") == std::optional<std::string_view> { "/bin" });
    CHECK(environmentValueOf(block.data(), "EMPTY") == std::optional<std::string_view> { "" });
    CHECK(environmentValueOf(block.data(), "ISOLINE") == std::nullopt);
    CHECK(environmentValueOf(block.data(), "HOME") == std::nullopt);
    CHECK(environmentValueOf(nullptr, "PATH") == std::nullopt);
    auto const none = std::to_array<char const*>({ nullptr });
    CHECK(environmentValueOf(none.data(), "PATH") == std::nullopt);
    // What the variable then selects.
    CHECK(cpuFeatureCapNamed(environmentValueOf(block.data(), "ISOLINE_CPU_FEATURE_CAP"))
          == named(CpuFeatureCap::Sse42));
    CHECK(cpuFeatureCapNamed(environmentValueOf(none.data(), "ISOLINE_CPU_FEATURE_CAP"))
          == named(std::nullopt));
}

TEST_CASE("CpuFeatureCap.hostProbeIsCapped")
{
    // The probe every selection reads is the hardware's within the cap this process runs under, which
    // ISOLINE_CPU_FEATURE_CAP named (none where unset, or where the build has no cap).
    auto const cap = cpuFeatureCapInForce();
    auto const uncapped = UncappedHostCpuFeatureProbe {}.features();
    auto const host = HostCpuFeatureProbe {}.features();
    INFO("cap " << (cap ? CpuFeatureCapTable[std::to_underlying(*cap)].name : std::string_view { "none" }));
    CHECK(host == cappedFeaturesOf(uncapped, cap));
    CHECK(uncapped.containsAll(host));
    if (!cap)
        CHECK(host == uncapped);
}

TEST_CASE("CpuFeatureCap.sse41FromThisProcessEnvironment", "[.cap]")
{
    // Run only by ctest, with ISOLINE_CPU_FEATURE_CAP=sse4.1 in its environment (tests/CMakeLists.txt): the
    // platform's own reader (environ, _NSGetEnviron(), GetEnvironmentVariableA) finds the value, and every
    // probe is capped by it. With an unknown name in the environment the same case aborts, naming the caps.
    auto const cap = cpuFeatureCapInForce();
    REQUIRE(cap.has_value());
    CHECK(*cap == CpuFeatureCap::Sse41);
    CHECK(HostCpuFeatureProbe {}.features()
          == cappedFeaturesOf(UncappedHostCpuFeatureProbe {}.features(), cap));
}
