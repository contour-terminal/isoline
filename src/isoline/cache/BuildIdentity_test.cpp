// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <isoline/cache/BuildIdentity.hpp>

using isoline::cache::buildIdentity;
using isoline::cache::Digest;

TEST_CASE("BuildIdentity.isNotZero")
{
    // A digest of all zeros is what an identity that was never computed would hold.
    CHECK(buildIdentity().value != Digest {});
}

TEST_CASE("BuildIdentity.isStableWithinABuild")
{
    // Through a volatile pointer, so that both calls run rather than fold into one constant.
    auto* volatile identityOf = &buildIdentity;
    auto const first = identityOf();
    auto const second = identityOf();
    CHECK(first == second);
}
