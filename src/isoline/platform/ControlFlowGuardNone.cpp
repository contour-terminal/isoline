// SPDX-License-Identifier: Apache-2.0
// The row of every platform whose code memory marks no call target: no control-flow guard (Windows has its
// own row, ControlFlowGuardWindows.cpp).
#include <memory>

#include <isoline/platform/ControlFlowGuard.hpp>

namespace isoline::platform
{

std::unique_ptr<IControlFlowGuard> makeSystemControlFlowGuard()
{
    return std::make_unique<NoControlFlowGuard>();
}

} // namespace isoline::platform
