// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>

#include <isoline/dap/Protocol.hpp>
#include <isoline/dap/detail/StopFilter.hpp>
#include <isoline/debug/PausedGuest.hpp>

using namespace isoline::dap;
using namespace isoline::dap::detail;
using isoline::debug::StopReason;

namespace
{
constexpr auto AllReasons = std::to_array({ StopReason::Breakpoint,
                                            StopReason::Step,
                                            StopReason::Pause,
                                            StopReason::Entry,
                                            StopReason::Trap,
                                            StopReason::Throw });
} // namespace

TEST_CASE("dap.StopFilter: what nobody asked for goes on at once", "[dap]")
{
    auto filter = StopFilter { Stops::No };
    CHECK(!filter.passes(StopReason::Breakpoint));
    CHECK(!filter.passes(StopReason::Step));
    CHECK(!filter.passes(StopReason::Pause));
    CHECK(filter.passes(StopReason::Entry));
    // The filters are as the client is told they are.
    CHECK(!filter.passes(StopReason::Trap));
    CHECK(filter.passes(StopReason::Throw));

    filter.set(ExceptionFilter::Trap, Stops::No);
    filter.set(ExceptionFilter::Throw, Stops::Yes);
    CHECK(filter.passes(StopReason::Trap));
    CHECK(!filter.passes(StopReason::Throw));
    // A clean-up that passes an exception on is no throw of the program's.
    CHECK(filter.passes(StopReason::Throw, Thrown::Again));
}

TEST_CASE("dap.StopFilter: an entry that was asked for is a stop once", "[dap]")
{
    auto filter = StopFilter { Stops::Yes };
    CHECK(!filter.passes(StopReason::Entry));
    CHECK(filter.passes(StopReason::Entry));
}

TEST_CASE("dap.StopFilter: without debugging, only a pause stops, and a step from it", "[dap]")
{
    auto filter = StopFilter { Stops::Yes, Debugging::Off };
    for (auto const reason: AllReasons)
        CHECK(filter.passes(reason) == (reason != StopReason::Pause && reason != StopReason::Step));
}
