// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>

#include <isoline/component/Features.hpp>

// The component model's gated features the tool admits, by how it hosts a component. Header only, so that a
// test of the debug server, which `cli` links, loads its components with what `isoline debug` loads them
// with.
namespace isoline::cli
{

/// How a component is hosted.
enum class ComponentHosting : uint8_t
{
    Command, ///< `run` and `debug`: one program of its owner's, run to its end.
    Service, ///< `serve`: instances that answer the network, and are kept alive.
};

/// The hostings a gated feature is admitted in.
enum class FeatureHostings : uint8_t
{
    CommandsOnly, ///< Not where the component faces the network.
    Every,        ///< Every hosting.
};

/// One gated feature the tool admits beyond WASI 0.3's own.
struct ComponentFeatureRow
{
    component::ComponentFeature feature; ///< The feature.
    FeatureHostings hostings;            ///< Where.
};

/// The gated features the tool admits beyond WASI 0.3's own. Adding one is adding a row.
inline constexpr auto ComponentFeatureRows = std::to_array<ComponentFeatureRow>({
    // What a toolchain's async guests use: the async built-ins, stackful lifts, error contexts.
    { .feature = component::ComponentFeature::MoreAsyncBuiltins, .hostings = FeatureHostings::Every },
    { .feature = component::ComponentFeature::StackfulAsync, .hostings = FeatureHostings::Every },
    { .feature = component::ComponentFeature::ErrorContext, .hostings = FeatureHostings::Every },
    // Threads of a component's own. Not for `serve`: whether an instance that faces the network and is kept
    // alive may have threads is a decision of its own. SharedThreading is admitted nowhere.
    { .feature = component::ComponentFeature::Threading, .hostings = FeatureHostings::CommandsOnly },
});

/// @param hosting How the component is hosted.
/// @return The features it is loaded and run with: WASI 0.3's, and the rows of ComponentFeatureRows that hold
///         there.
[[nodiscard]] constexpr component::ComponentFeatureSet componentFeaturesFor(ComponentHosting hosting) noexcept
{
    auto features = component::ComponentFeatureSet::wasi03();
    for (auto const& row: ComponentFeatureRows)
        if (row.hostings == FeatureHostings::Every || hosting == ComponentHosting::Command)
            features = features.with(row.feature);
    return features;
}

} // namespace isoline::cli
