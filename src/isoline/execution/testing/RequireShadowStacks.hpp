// SPDX-License-Identifier: Apache-2.0
#pragma once

// The first line of every [shadow-stack] case: it skips unless this process runs on a shadow stack, and fails
// where the runner could and the build asked for one (ShadowStacks.hpp's decision). Test support.

#include <catch2/catch_test_macros.hpp>

#include <isoline/execution/testing/ShadowStacks.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>

namespace isoline::execution::testing
{

/// Skips the calling [shadow-stack] case unless this process runs on a shadow stack, or fails it where it
/// could and should.
inline void requireShadowStacks()
{
    auto const status = platform::makeSystemShadowStackStatus();
    auto const decision = shadowStackDecisionOf(*status, ThisShadowStackBuild);
    if (decision.action == ShadowStackCase::Skips)
        SKIP(decision.reason);
    if (decision.action == ShadowStackCase::Fails)
        FAIL(decision.reason);
}

} // namespace isoline::execution::testing
