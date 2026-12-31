// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>

#include <isoline/component/Features.hpp>

// The component model's gated features the tool admits. Header only, so that a test of the debug server,
// which `cli` links, loads its components with what `isoline debug` loads them with.
namespace isoline::cli
{

/// The gated features the tool admits beyond WASI 0.3's own, in every verb. Adding one is adding a row.
/// SharedThreading is not among them.
inline constexpr auto AdmittedComponentFeatures = std::to_array<component::ComponentFeature>({
    // What a toolchain's async guests use: the async built-ins, stackful lifts, error contexts.
    component::ComponentFeature::MoreAsyncBuiltins,
    component::ComponentFeature::StackfulAsync,
    component::ComponentFeature::ErrorContext,
    // Threads of a component's own. In `serve` they live in the store of one request, and end with it.
    component::ComponentFeature::Threading,
});

/// @return The features a component is loaded and run with: WASI 0.3's, and AdmittedComponentFeatures.
[[nodiscard]] constexpr component::ComponentFeatureSet admittedComponentFeatures() noexcept
{
    auto features = component::ComponentFeatureSet::wasi03();
    for (auto const feature: AdmittedComponentFeatures)
        features = features.with(feature);
    return features;
}

} // namespace isoline::cli
