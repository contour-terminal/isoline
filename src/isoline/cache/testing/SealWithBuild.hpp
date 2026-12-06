// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <isoline/cache/BuildIdentity.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/MacKey.hpp>

namespace isoline::cache::testing
{

/// sealObject() under @p build rather than this build's identity: an object another build made, as a
/// cache that must treat it as a miss sees it (Cache.wrongBuildIsAMiss). It adds no
/// capability beyond MacKey::authenticate(), which any key holder has; it lives in testing/ so that no
/// production code reaches for detail::sealObject() by accident and seals under a build it is not.
/// @param key The key holder's key.
/// @param contents What to seal.
/// @param build The build the object claims to come from.
/// @return The object.
[[nodiscard]] VerifiedObject sealObjectWithBuild(MacKey const& key,
                                                 ObjectContents contents,
                                                 BuildIdentity build);

} // namespace isoline::cache::testing
