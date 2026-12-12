// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's SIMD tiers as the executed SIMD tests run them (P5b Decision D27): a module compiled at every
// SimdTierTable row in both modes, run where the host has the tier; a tier the host lacks is skipped with the
// features it misses named, and the skips counted; where the host runs no x86-64 code, every tier is compiled
// and none run. And every function of a module selected at a tier, for the selection's scans, which need no
// host, and what D10's scan of encoded code under AVX refuses. Shared by the integer and the float SIMD tests
// (P5b Tasks 21, 22 and 23). Test support, linked into no shipped binary.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/compiler/x86_64/testing/SimdLowering.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::compiler::x86_64::testing
{

/// The features of @p tier the host lacks, by name; none where it runs the tier.
[[nodiscard]] inline std::string missingFeaturesOf(SimdTierRow const& tier)
{
    auto const host = execution::HostCpuFeatureProbe {}.features();
    auto missing = std::string {};
    for (auto const& row: machine::CpuFeatureTable)
        if (tier.features.contains(row.feature) && !host.contains(row.feature))
            missing += std::format("{}{}", missing.empty() ? "" : ", ", row.name);
    return missing;
}

/// What one tier run was given: the tier, the mode, and its instance.
struct TierRun
{
    SimdTierRow const& tier;                        ///< The tier.
    runtime::ExecutionMode mode;                    ///< The mode.
    execution::testing::CompiledInstance& instance; ///< The module, instantiated.
};

/// Both execution modes, Deterministic first.
inline constexpr auto BothModes =
    std::to_array({ runtime::ExecutionMode::Deterministic, runtime::ExecutionMode::Production });

/// @p module compiled at every tier of @p tiers in every mode of @p modes, and @p run on each the host runs,
/// its instance set up by @p options. A tier the host lacks is skipped with what it misses named, and the
/// skips counted; a host that runs no x86-64 code compiles every tier and runs none, and the test is skipped.
template <typename Run>
void atTiers(std::shared_ptr<validate::ValidatedModule const> const& module,
             std::span<runtime::ExecutionMode const> modes,
             Run const& run,
             execution::testing::InstanceOptions const& options = {},
             std::span<SimdTierRow const> tiers = SimdTierTable)
{
    auto skipped = std::vector<std::string> {};
    auto executed = 0U;
    auto const runsX64 = execution::testing::hostRuns(machine::Architecture::X64);
    for (auto const& tier: tiers)
        for (auto const mode: modes)
        {
            INFO("tier " << tier.name << ", mode " << static_cast<int>(mode));
            auto const config =
                execution::testing::configFor(machine::Architecture::X64, mode, tier.features);
            if (!runsX64)
            {
                auto const code = compileSimd(*module, config);
                if (!code)
                    UNSCOPED_INFO("refused: " << describe(code.error()));
                REQUIRE(code.has_value());
                continue;
            }
            if (auto const missing = missingFeaturesOf(tier); !missing.empty())
            {
                skipped.push_back(std::format("{} (no {})", tier.name, missing));
                continue;
            }
            auto instance = instantiateSimd(module, config, options);
            if (!instance)
                UNSCOPED_INFO("refused: " << describe(instance.error()));
            REQUIRE(instance.has_value());
            run(TierRun { .tier = tier, .mode = mode, .instance = **instance });
            ++executed;
        }
    if (!runsX64)
        SKIP("the code is x86-64's: every tier compiled, none run");
    // Each skipped tier is named once per mode.
    for (auto const& tier: skipped)
        WARN("tier skipped: " << tier);
    WARN(std::format("{} tier runs skipped of {}", skipped.size(), tiers.size() * modes.size()));
    REQUIRE(executed > 0);
}

/// What a test does at one tier, which @p run is given the compiled instance and the mode for: the module of
/// @p wat compiled in both modes at every tier, run where the host runs the tier (atTiers()).
template <typename Run>
void atEveryTier(std::string_view wat, Run const& run)
{
    atTiers(execution::testing::moduleOf(wat), BothModes, [&](TierRun const& tierRun) {
        run(tierRun.instance, tierRun.mode);
    });
}

/// Every one of the first @p functions functions of @p bytes, selected for @p features in @p mode (and
/// verified by the machine verifier, selectOf()): what each row's scan reads.
template <typename Visit>
void selectEvery(std::vector<std::byte> const& bytes,
                 std::size_t functions,
                 machine::CpuFeatures features,
                 runtime::ExecutionMode mode,
                 Visit const& visit)
{
    for (auto const codeIndex: std::views::iota(std::size_t { 0 }, functions))
    {
        auto options = simdSelection(features);
        options.translation.mode = mode;
        options.translation.codeIndex = static_cast<uint32_t>(codeIndex);
        auto selected = selectOf(bytes, options);
        visit(*selected);
    }
}

/// Whether @p row is a legacy SSE form of an XMM register: neither a VEX nor an EVEX prefix (an AVX-512
/// row's, D23), an XMM operand (D10 forbids one in code selected for AVX: the SSE/AVX transition).
[[nodiscard]] inline bool isLegacySse(EncodingRow const& row) noexcept
{
    auto const kind = prefixRow(row.prefix).kind;
    return kind != PrefixKind::Vex && kind != PrefixKind::Evex
           && std::ranges::any_of(row.slots,
                                  [](auto const& slot) { return slot.kind == OperandKind::Vector; });
}

} // namespace isoline::compiler::x86_64::testing
