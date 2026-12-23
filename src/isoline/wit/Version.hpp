// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <compare>
#include <cstdint>
#include <string>
#include <string_view>

#include <isoline/wit/WitError.hpp>

namespace isoline::wit
{

/// A SemVer 2.0.0 version, as WIT spells package versions and gate versions.
struct Version
{
    uint64_t major = 0;     ///< The major version.
    uint64_t minor = 0;     ///< The minor version.
    uint64_t patch = 0;     ///< The patch version.
    std::string prerelease; ///< The dot-separated pre-release identifiers after `-`; empty for none.
    std::string build;      ///< The dot-separated build identifiers after `+`; empty for none.

    /// Orders by the fields in declaration order. A versioned reference matches only a package of
    /// exactly its version (as wit-parser), so this is an ordering for containers, not SemVer
    /// precedence.
    auto operator<=>(Version const&) const = default;
};

/// Parses a SemVer 2.0.0 version: three numeric parts without leading zeros, an optional pre-release
/// (numeric identifiers without leading zeros) and an optional build, every identifier non-empty and
/// made of `[0-9A-Za-z-]`.
/// @param text The version text.
/// @return The version, or InvalidVersion naming @p text; the error carries no file or position, which
///         the caller supplies.
[[nodiscard]] WitResult<Version> parseVersion(std::string_view text);

/// A version as SemVer spells it.
/// @param version The version.
/// @return `major.minor.patch`, then `-prerelease` and `+build` when present.
[[nodiscard]] std::string toString(Version const& version);

} // namespace isoline::wit
