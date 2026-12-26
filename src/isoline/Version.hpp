// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string_view>

#include <isoline/VersionConfig.hpp>

namespace isoline
{

/// A semantic version: major.minor.patch, and a pre-release label such as `beta.1`.
struct Version
{
    int major;                   ///< Incremented on incompatible API changes.
    int minor;                   ///< Incremented on backwards-compatible additions.
    int patch;                   ///< Incremented on backwards-compatible fixes.
    std::string_view prerelease; ///< The pre-release label (`beta.1` of `1.0.0-beta.1`); empty for a release.
    std::string_view text;       ///< The whole version as text: `1.0.0-beta.1`, or `1.0.0` for a release.
};

/// The version of the Isoline library.
/// @return The library's version, taken from the build's project version.
[[nodiscard]] constexpr Version version() noexcept
{
    return Version { .major = config::versionMajor,
                     .minor = config::versionMinor,
                     .patch = config::versionPatch,
                     .prerelease = config::versionPrerelease,
                     .text = config::versionString };
}

} // namespace isoline
