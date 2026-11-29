// SPDX-License-Identifier: Apache-2.0
// The Windows scenarios: none beyond the common ones. Chaining is the system's own (a vectored handler
// returns EXCEPTION_CONTINUE_SEARCH), so there is no previous disposition to chain to.

#include <span>

#include "FaultProbe.hpp"

namespace isoline::faults
{

bool interceptsFaults()
{
    // A vectored exception handler cannot be read back: install()'s success is all there is to check.
    return true;
}

std::span<ProbeScenario const> platformScenarios() noexcept
{
    return {};
}

} // namespace isoline::faults
