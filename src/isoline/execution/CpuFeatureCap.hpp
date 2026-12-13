// SPDX-License-Identifier: Apache-2.0
#pragma once

// The CPU feature cap (issue #178): a ceiling on the features HostCpuFeatureProbe reports, so that a host
// with more (a self-hosted runner's AVX-512) runs the code paths of a host with less (the hosted runners'
// AVX2). The engine selects code by the probe alone (the compiler's target features from an engine config's
// cpuFeatures, the execution engines' check of them, the shared bulk kernels' tier), so a capped probe caps
// every selection at once.
//
// The cap exists in test builds alone. cpuFeatureCapInForce() is CMake-selected
// (cmake/IsolineCpuFeatureCap.cmake): where ISOLINE_TEST_CPU_FEATURE_CAP is on (its default is
// ISOLINE_TESTING), the operating system's file reads the environment variable ISOLINE_CPU_FEATURE_CAP once,
// at the first probe, and refuses a name no row has by ending the process; elsewhere CpuFeatureCapNone.cpp
// answers none and reads nothing. A runtime knob that lowers code selection is an attack surface and a
// support burden, so a library built without the tests has none.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

/// A ceiling on the CPU features the engine selects code by: the running CPU's features within it are what a
/// test build's HostCpuFeatureProbe reports.
enum class CpuFeatureCap : uint8_t
{
    Baseline, ///< No optional feature: x86-64's SSE2 (psABI x86-64-v1), arm64's Armv8.0 (no LSE, no CSSC).
    Ssse3,    ///< x86-64: SimdTierTable's SSSE3 tier.
    Sse41,    ///< x86-64: SimdTierTable's SSE4.1 tier.
    Sse42,    ///< x86-64: SimdTierTable's SSE4.2 tier and POPCNT (psABI x86-64-v2).
    Avx2, ///< x86-64: SimdTierTable's AVX2 tier, LZCNT, BMI1 and BMI2 (psABI x86-64-v3): GitHub's hosted x64
          ///< runners, without AVX-512 and AVX-VNNI.
    Avx512,     ///< x86-64: SimdTierTable's AVX-512 tier and the AVX2 cap's scalar features (P5b D25).
    Avx512Full, ///< x86-64: SimdTierTable's AVX-512 full tier and the AVX2 cap's scalar features (P5b D25).
};

/// The last CpuFeatureCap enumerator.
inline constexpr auto LastCpuFeatureCap = CpuFeatureCap::Avx512Full;

/// The environment variable a test build reads its cap from.
inline constexpr auto CpuFeatureCapVariable = std::string_view { "ISOLINE_CPU_FEATURE_CAP" };

/// One cap: its name and the features it leaves the probe.
struct CpuFeatureCapRow
{
    CpuFeatureCap cap;                    ///< The cap; equal to the row's index.
    std::string_view name;                ///< As ISOLINE_CPU_FEATURE_CAP names it.
    compiler::machine::CpuFeatures keeps; ///< The features it leaves; every other is masked.
};

namespace detail
{
    /// The features of SimdTierTable's tier @p name.
    [[nodiscard]] consteval compiler::machine::CpuFeatures simdTierNamed(std::string_view name)
    {
        return std::ranges::find(compiler::x86_64::SimdTierTable, name, &compiler::x86_64::SimdTierRow::name)
            ->features;
    }

    /// @p x64 and every arm64 feature: an x86-64 cap leaves an arm64 host as it is.
    [[nodiscard]] consteval compiler::machine::CpuFeatures onX64Only(compiler::machine::CpuFeatures x64)
    {
        auto features = x64;
        for (auto const& row: compiler::machine::CpuFeatureTable)
            if (row.architecture == compiler::machine::Architecture::Arm64)
                features = features.with(row.feature);
        return features;
    }
} // namespace detail

/// Every cap, lowest first, each keeping every feature of the caps below it. The x86-64 rows are
/// SimdTierTable's tiers with the scalar features of the psABI level they belong to (SimdTierTable leaves
/// those out of every tier); they leave arm64's features alone.
inline constexpr auto CpuFeatureCapTable = [] {
    using enum compiler::machine::CpuFeature;
    // Positional rows: MSVC refuses designated initializers in a braced list within a lambda.
    return std::to_array<CpuFeatureCapRow>({
        { CpuFeatureCap::Baseline, "baseline", {} },
        { CpuFeatureCap::Ssse3, "ssse3", detail::onX64Only(detail::simdTierNamed("SSSE3")) },
        { CpuFeatureCap::Sse41, "sse4.1", detail::onX64Only(detail::simdTierNamed("SSE4.1")) },
        { CpuFeatureCap::Sse42, "sse4.2", detail::onX64Only(detail::simdTierNamed("SSE4.2").with(Popcnt)) },
        { CpuFeatureCap::Avx2,
          "avx2",
          detail::onX64Only(detail::simdTierNamed("AVX2").with(Popcnt).with(Lzcnt).with(Bmi1).with(Bmi2)) },
        { CpuFeatureCap::Avx512,
          "avx512",
          detail::onX64Only(
              detail::simdTierNamed("AVX-512").with(Popcnt).with(Lzcnt).with(Bmi1).with(Bmi2)) },
        { CpuFeatureCap::Avx512Full,
          "avx512-full",
          detail::onX64Only(
              detail::simdTierNamed("AVX-512 full").with(Popcnt).with(Lzcnt).with(Bmi1).with(Bmi2)) },
    });
}();

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: CpuFeatureCapTable)
        {
            if (std::to_underlying(row.cap) != index)
                return false;
            if (index > 0
                && (!row.keeps.containsAll(CpuFeatureCapTable[index - 1].keeps)
                    || std::ranges::contains(
                        CpuFeatureCapTable | std::views::take(index), row.name, &CpuFeatureCapRow::name)))
                return false;
            ++index;
        }
        return index == std::to_underlying(LastCpuFeatureCap) + std::size_t { 1 };
    }(),
    "CpuFeatureCapTable must hold one row per CpuFeatureCap, at the index of its enumerator, each named once "
    "and "
    "keeping every feature of the rows above it");

/// The features of @p probed that @p cap keeps.
/// @param probed What the CPU reports.
/// @param cap The cap; none keeps every feature.
/// @return @p probed within @p cap.
[[nodiscard]] constexpr compiler::machine::CpuFeatures cappedFeaturesOf(
    compiler::machine::CpuFeatures probed, std::optional<CpuFeatureCap> cap) noexcept
{
    if (!cap)
        return probed;
    return probed.without(probed.without(CpuFeatureCapTable[std::to_underlying(*cap)].keeps));
}

/// The x86-64 features @p cap keeps that @p probed lacks. A cap only masks (cappedFeaturesOf()), so on a CPU
/// below it a run under the cap selects the code of the tier the CPU reaches, not the cap's own: what a
/// tier-forced fuzz run must refuse rather than count as the cap's hours.
/// @param probed What the CPU reports, uncapped (UncappedHostCpuFeatureProbe).
/// @param cap The cap.
/// @return The features missing; empty where @p probed reaches @p cap.
[[nodiscard]] constexpr compiler::machine::CpuFeatures x64FeaturesMissingFor(
    compiler::machine::CpuFeatures probed, CpuFeatureCap cap) noexcept
{
    auto const keeps = CpuFeatureCapTable[std::to_underlying(cap)].keeps;
    auto const x64 = compiler::machine::featuresOf(compiler::machine::Architecture::X64);
    return keeps.without(keeps.without(x64)).without(probed);
}

/// The highest cap the x86-64 features of @p probed reach: the tier an x86-64 CPU runs at uncapped, and the
/// highest one a run on it can be capped to. Baseline for a CPU without x86-64's optional features.
/// @param probed What the CPU reports, uncapped (UncappedHostCpuFeatureProbe).
/// @return The last row of CpuFeatureCapTable that x64FeaturesMissingFor() finds nothing missing for.
[[nodiscard]] constexpr CpuFeatureCap highestX64CapOf(compiler::machine::CpuFeatures probed) noexcept
{
    auto highest = CpuFeatureCap::Baseline;
    for (auto const& row: CpuFeatureCapTable)
        if (x64FeaturesMissingFor(probed, row.cap) == compiler::machine::CpuFeatures {})
            highest = row.cap;
    return highest;
}

/// A probe within a cap: another probe's features, each one the cap does not keep masked.
class CappedCpuFeatureProbe final: public ICpuFeatureProbe
{
  public:
    /// @param probed The probe it caps, which must outlive it.
    /// @param cap The cap; none passes @p probed through.
    CappedCpuFeatureProbe(ICpuFeatureProbe const& probed, std::optional<CpuFeatureCap> cap) noexcept:
        _probed { probed }, _cap { cap }
    {
    }

    [[nodiscard]] compiler::machine::CpuFeatures features() const noexcept override
    {
        return cappedFeaturesOf(_probed.features(), _cap);
    }

  private:
    ICpuFeatureProbe const& _probed;
    std::optional<CpuFeatureCap> _cap;
};

/// Why a value of ISOLINE_CPU_FEATURE_CAP is refused.
enum class CpuFeatureCapError : uint8_t
{
    UnknownName, ///< No row of CpuFeatureCapTable has the name.
};

/// The cap a value of ISOLINE_CPU_FEATURE_CAP names.
/// @param value The variable's value; none where it is unset.
/// @return The cap; none where the variable is unset or empty; UnknownName where no row has the name.
[[nodiscard]] constexpr std::expected<std::optional<CpuFeatureCap>, CpuFeatureCapError> cpuFeatureCapNamed(
    std::optional<std::string_view> value) noexcept
{
    if (!value || value->empty())
        return std::nullopt;
    auto const found = std::ranges::find(CpuFeatureCapTable, *value, &CpuFeatureCapRow::name);
    if (found == CpuFeatureCapTable.end())
        return std::unexpected { CpuFeatureCapError::UnknownName };
    return found->cap;
}

/// What a test build says before it ends the process over @p value, which names no cap.
/// @param value The variable's value.
/// @return The message: the variable, the value and every cap's name.
[[nodiscard]] inline std::string cpuFeatureCapRefusal(std::string_view value)
{
    auto message = std::string { CpuFeatureCapVariable };
    message += "=";
    message += value;
    message += " names no CPU feature cap; the caps are";
    auto separator = std::string_view { " " };
    for (auto const& row: CpuFeatureCapTable)
    {
        message += separator;
        message += row.name;
        separator = ", ";
    }
    message += " (src/isoline/execution/CpuFeatureCap.hpp)";
    return message;
}

/// The value of the variable @p name in the environment block @p environment: the seam a POSIX test build's
/// cpuFeatureCapInForce() reads `environ` through.
/// @param environment The block: "name=value" strings up to a null pointer; null where there is none.
/// @param name The variable.
/// @return Its value, viewing the block; none where the block holds no entry of it.
[[nodiscard]] constexpr std::optional<std::string_view> environmentValueOf(char const* const* environment,
                                                                           std::string_view name) noexcept
{
    if (environment == nullptr)
        return std::nullopt;
    auto const entries = std::views::iota(environment)
                         | std::views::take_while([](char const* const* entry) { return *entry != nullptr; });
    for (auto const entry: entries)
    {
        auto const text = std::string_view { *entry };
        if (text.size() > name.size() && text.starts_with(name) && text[name.size()] == '=')
            return text.substr(name.size() + 1);
    }
    return std::nullopt;
}

/// The cap @p value names, or the end of the process: what a test build's cpuFeatureCapInForce() makes of
/// ISOLINE_CPU_FEATURE_CAP. A name no row has is a runner misconfigured, which must not test the uncapped CPU
/// silently: the process prints cpuFeatureCapRefusal() to the standard error and aborts.
/// @param value The variable's value; none where it is unset.
/// @return The cap; none where the variable is unset or empty.
[[nodiscard]] std::optional<CpuFeatureCap> cpuFeatureCapOrAbort(
    std::optional<std::string_view> value) noexcept;

/// The cap in force for this process: in a test build (ISOLINE_TEST_CPU_FEATURE_CAP), the one
/// ISOLINE_CPU_FEATURE_CAP names, read once, at the first call (cpuFeatureCapOrAbort()); in any other build
/// none, and the environment is never read.
/// @return The cap; none where none is in force.
[[nodiscard]] std::optional<CpuFeatureCap> cpuFeatureCapInForce() noexcept;

} // namespace isoline::execution
