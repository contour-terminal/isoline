// SPDX-License-Identifier: Apache-2.0
// Windows has no park-wake row: WakeByAddressSingle is not documented as callable from where an interrupt may
// come, so its waits park in slices (ConditionWaiter) until a row exists (D7).

#include <span>

#include <isoline/runtime/Waiting.hpp>

namespace isoline::runtime
{

std::span<ParkWakeFactory const> hostParkWakeFactories() noexcept
{
    return {};
}

} // namespace isoline::runtime
