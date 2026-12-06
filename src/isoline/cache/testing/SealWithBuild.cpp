// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/testing/SealWithBuild.hpp>

#include <utility>

#include <isoline/cache/detail/EnvelopeSeams.hpp>

namespace isoline::cache::testing
{

VerifiedObject sealObjectWithBuild(MacKey const& key, ObjectContents contents, BuildIdentity build)
{
    return detail::sealObject(key, std::move(contents), build, ObjectLimits {});
}

} // namespace isoline::cache::testing
