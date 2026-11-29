// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <isoline/cache/Digest.hpp>

namespace isoline::cache
{

/// What this build of the engine is: a SHA-256 over every file the engine is built from, the compiler,
/// the configuration and the ISOLINE_* options (cmake/IsolineBuildIdentity.cmake). Two builds that could
/// compile a module differently have different identities, so a cache key that holds it never names an
/// object another build compiled (spec §14 rule 4). It depends on the content of the files, not on where
/// the trees lie.
struct BuildIdentity
{
    Digest value; ///< The SHA-256 of the build's inputs.

    /// Two identities are equal when their digests are.
    [[nodiscard]] bool operator==(BuildIdentity const&) const = default;
};

/// The identity of the build this library was compiled in, computed when it was built.
/// @return The build identity, the same on every call.
[[nodiscard]] BuildIdentity buildIdentity() noexcept;

} // namespace isoline::cache
