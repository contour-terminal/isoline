// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <string_view>
#include <vector>

#include <isoline/compiler/machine/TargetDescription.hpp>

// The CPU feature sets compiled threads code is tested under (P21 D16): a feature whose atomics lowering has
// a fallback is tested without it too, so that a host with the feature still runs the fallback.
namespace isoline::testing
{

/// One feature set compiled threads code is tested under: the host's own features without @c removed.
struct CompiledFeatureRow
{
    std::string_view name;                     ///< Its name: a participant's, a section's.
    compiler::machine::CpuFeatures removed {}; ///< What it takes from the host's features.
};

/// Every feature set: the host's own, and without LSE, where arm64 lowers its atomics to LL/SC loops.
/// Adding a fallback is adding a row.
inline constexpr auto CompiledFeatureRows = std::to_array<CompiledFeatureRow>({
    { .name = "compiled", .removed = {} },
    { .name = "compiled.llsc",
      .removed = compiler::machine::CpuFeatures {}.with(compiler::machine::CpuFeature::Lse) },
});

/// A feature set of a row, on one host.
struct CompiledFeatureSet
{
    std::string_view name;                   ///< The row's name.
    compiler::machine::CpuFeatures features; ///< The host's features without the row's.
};

/// The feature sets of CompiledFeatureRows on a host of @p host features, each that differs from every
/// earlier one: a row that removes nothing the host has is left out.
/// @param host The host's CPU features.
/// @return They, the host's own first.
[[nodiscard]] inline std::vector<CompiledFeatureSet> compiledFeatureSetsOf(
    compiler::machine::CpuFeatures host)
{
    auto sets = std::vector<CompiledFeatureSet> {};
    for (auto const& row: CompiledFeatureRows)
    {
        auto const features = host.without(row.removed);
        if (std::ranges::none_of(sets,
                                 [&](CompiledFeatureSet const& set) { return set.features == features; }))
            sets.push_back({ .name = row.name, .features = features });
    }
    return sets;
}

} // namespace isoline::testing
