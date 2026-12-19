// SPDX-License-Identifier: Apache-2.0
#pragma once

// The first line of every case that needs guard-page code: it skips, with the reason, unless this host runs
// it (execution::hostRunsGuardPageCode(), the target row's offer the compiler refuses by). A backend whose
// row starts offering guard-page code runs every such case, with no test edit. Test support.

#include <catch2/catch_test_macros.hpp>

#include <isoline/execution/CompiledExecutor.hpp>

namespace isoline::execution::testing
{

/// Skips the calling case unless this host runs compiled code, and its backend guard-page code.
inline void requireGuardPageCode()
{
    if (!hostRunsCompiledCode())
        SKIP("this host runs no compiled code");
    if (!hostRunsGuardPageCode())
        SKIP("this host's backend withholds guard-page code (TargetRow::guardPages)");
}

} // namespace isoline::execution::testing
