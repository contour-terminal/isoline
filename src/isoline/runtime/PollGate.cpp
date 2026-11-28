// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/PollGate.hpp>

#include <core/Assert.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>

#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::runtime
{

std::expected<void, Trap> PollGate::pollApart(PollSite site, uint64_t& stepsLeft) noexcept
{
    if (_path == PollPath::ThroughStore)
    {
        // No commit first: on this path every charge is the store's own, so the countdown is
        // reload()'s value from the poll before, unless the executor broke the commit/reload
        // contract, which this checks.
        Require(stepsLeft == reload());
        auto polled = _store->poll(site);
        stepsLeft = reload();
        return polled;
    }
    // Interrupted: poll() saw it, and at one poll Interrupted beats StepLimitExceeded.
    return trap(TrapCode::Interrupted);
}

} // namespace isoline::runtime
