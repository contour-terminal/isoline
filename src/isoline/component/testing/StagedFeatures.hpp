// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <isoline/component/Features.hpp>

namespace isoline::component::testing
{

/// Test-only access to the staged features (Implementation::Staged): the maker of StagedFeaturesKey. Not
/// part of the embedding API, and not installed: a staged feature's runtime is incomplete, so only the
/// tests and the spec runner validate it.
struct StagedFeaturesAccess
{
    /// The key to ComponentFeatureSet::admittingStaged().
    /// @return The key.
    [[nodiscard]] static constexpr StagedFeaturesKey key() noexcept { return {}; }
};

/// @p features, admitting the staged features it enables to validation
/// (ComponentFeatureSet::admittingStaged()).
/// @param features The set.
/// @return A copy of @p features that admits staged features; it enables the same features.
[[nodiscard]] constexpr ComponentFeatureSet admittingStaged(ComponentFeatureSet features) noexcept
{
    return features.admittingStaged(StagedFeaturesAccess::key());
}

} // namespace isoline::component::testing
