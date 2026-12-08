// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <memory>

#include "AllocationCounter.hpp"
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Waiting.hpp>

using isoline::runtime::Interrupter;
using isoline::runtime::InterruptState;
using isoline::runtime::ParkWakeTable;

namespace
{

/// Whether interrupting @p interrupter, twice, allocates nothing and raises it.
bool interruptsWithoutAllocating(Interrupter& interrupter)
{
    auto const before = isoline::testing::allocationCounts().allocatedBytes;
    interrupter.interrupt();
    interrupter.interrupt();
    auto const after = isoline::testing::allocationCounts().allocatedBytes;
    return after == before && interrupter.state() == InterruptState::Interrupted;
}

} // namespace

TEST_CASE("Interrupter.interruptIsWaitFree", "[threading]")
{
    // interrupt() is one store and one call of the wake: it allocates nothing, with no wake, with the slice
    // environment's (none), and with every park-wake row this host has. That the rows' wakes take no lock is
    // checked on their bodies (Interrupter.wakeIsAsyncSignalSafe's allow-list).
    SECTION("no wake")
    {
        auto interrupter = Interrupter {};
        CHECK(interruptsWithoutAllocating(interrupter));
    }
    SECTION("slices")
    {
        auto const environment =
            isoline::runtime::SystemWaitEnvironment { isoline::runtime::DefaultWaitInterruptSlice };
        auto interrupter = Interrupter { environment.interruptWake() };
        CHECK(interruptsWithoutAllocating(interrupter));
    }
    for (auto const& factory: isoline::runtime::hostParkWakeFactories())
    {
        DYNAMIC_SECTION(ParkWakeTable[static_cast<std::size_t>(factory.wake)].name)
        {
            auto const environment = isoline::runtime::SystemWaitEnvironment::create(
                factory.wake, isoline::runtime::DefaultParkSpin);
            REQUIRE(environment.has_value());
            auto interrupter = Interrupter { (*environment)->interruptWake() };
            CHECK(interruptsWithoutAllocating(interrupter));
        }
    }
}
