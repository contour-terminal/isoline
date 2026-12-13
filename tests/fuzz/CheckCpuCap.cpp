// SPDX-License-Identifier: Apache-2.0
// isoline-fuzz-cpu
//
// What a fuzz campaign runs on, before it fuzzes (fuzz.yml): the CPU's features as the probe reports them
// uncapped, the highest CPU feature cap they reach (an x86-64 tier), the cap ISOLINE_CPU_FEATURE_CAP names,
// and the features in force under it, which every fuzz process of the run selects its code by. A cap only
// masks (CpuFeatureCap.hpp), so a cap above the CPU would quietly run the CPU's own tier: the tool refuses
// that, and a cap the build ignores, so that a tier-forced run's hours are the tier's. Exits with 0; 1 when
// the cap is above the CPU, is an x86-64 tier on another architecture, or is not in force; 2 on a usage
// error. An unknown cap name ends the process, naming the caps (cpuFeatureCapOrAbort()). -h and --help print
// its usage.
#include <cstdio>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/HostArchitecture.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/execution/CpuFeatureCap.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>

namespace
{

using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CpuFeatures;
using isoline::execution::CpuFeatureCap;
using isoline::execution::CpuFeatureCapTable;

constexpr auto ExitSuccess = 0;
constexpr auto ExitRefused = 1;
constexpr auto ExitUsage = 2;

constexpr auto Usage = std::string_view {
    "usage: isoline-fuzz-cpu\n\n"
    "Prints the CPU's features, the highest CPU feature cap they reach, the cap ISOLINE_CPU_FEATURE_CAP "
    "names "
    "and the features in force under it. Fails when the cap is above the CPU, is an x86-64 tier on another "
    "architecture, or is not in force (a build without ISOLINE_TEST_CPU_FEATURE_CAP).\n"
};

/// @p features by name, or a word for none.
[[nodiscard]] std::string namesOrNone(CpuFeatures features)
{
    auto names = isoline::compiler::x86_64::namesOf(features);
    return names.empty() ? std::string { "no optional feature" } : names;
}

/// The name of @p cap, or a word for none.
[[nodiscard]] std::string_view nameOf(std::optional<CpuFeatureCap> cap)
{
    return cap ? CpuFeatureCapTable[std::to_underlying(*cap)].name : std::string_view { "none" };
}

} // namespace

int main(int argc, char const* argv[], char const* envp[])
{
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) }.subspan(1);
    if (arguments.size() == 1
        && (std::string_view { arguments[0] } == "-h" || std::string_view { arguments[0] } == "--help"))
    {
        std::print("{}", Usage);
        return ExitSuccess;
    }
    if (!arguments.empty())
    {
        std::print(stderr, "isoline-fuzz-cpu: it takes no argument\n\n{}", Usage);
        return ExitUsage;
    }

    auto const requested =
        isoline::execution::environmentValueOf(envp, isoline::execution::CpuFeatureCapVariable);
    auto const cap = isoline::execution::cpuFeatureCapInForce();
    auto const uncapped = isoline::execution::UncappedHostCpuFeatureProbe {}.features();
    auto const inForce = isoline::execution::HostCpuFeatureProbe {}.features();
    auto const isX64 = isoline::HostArchitecture == Architecture::X64;

    std::println("CPU features: {}", namesOrNone(uncapped));
    if (isX64)
        std::println("highest cap the CPU reaches: {}",
                     nameOf(isoline::execution::highestX64CapOf(uncapped)));
    std::println("cap: {}", nameOf(cap));
    std::println("features in force: {}", namesOrNone(inForce));

    if (!cap)
    {
        if (requested && !requested->empty())
        {
            std::println(stderr,
                         "isoline-fuzz-cpu: {}={} is not in force: this build reads no cap "
                         "(ISOLINE_TEST_CPU_FEATURE_CAP is off)",
                         isoline::execution::CpuFeatureCapVariable,
                         *requested);
            return ExitRefused;
        }
        return ExitSuccess;
    }
    if (!isX64)
    {
        // Above the baseline the caps are x86-64 tiers, which leave another architecture's features whole.
        if (*cap != CpuFeatureCap::Baseline)
        {
            std::println(stderr,
                         "isoline-fuzz-cpu: the cap {} is an x86-64 tier, which caps nothing here",
                         nameOf(cap));
            return ExitRefused;
        }
        return ExitSuccess;
    }
    auto const missing = isoline::execution::x64FeaturesMissingFor(uncapped, *cap);
    if (missing != CpuFeatures {})
    {
        std::println(
            stderr,
            "isoline-fuzz-cpu: the cap {} needs {}, which this CPU lacks: under it the run would select "
            "the {} tier's code, not the cap's",
            nameOf(cap),
            isoline::compiler::x86_64::namesOf(missing),
            nameOf(isoline::execution::highestX64CapOf(uncapped)));
        return ExitRefused;
    }
    return ExitSuccess;
}
