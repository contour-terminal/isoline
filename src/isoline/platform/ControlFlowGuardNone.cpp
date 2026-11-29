// SPDX-License-Identifier: Apache-2.0
// The row of every platform whose code memory marks no call target: no control-flow guard. Windows takes it
// too until its own row (ControlFlowGuardWindows.cpp, P7 Task 4): a process not built with /guard:cf
// enforces none, and wine never does.
#include <memory>

#include <isoline/platform/ControlFlowGuard.hpp>

namespace isoline::platform
{

std::unique_ptr<IControlFlowGuard> makeSystemControlFlowGuard()
{
    return std::make_unique<NoControlFlowGuard>();
}

} // namespace isoline::platform
