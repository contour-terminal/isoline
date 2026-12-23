// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "ReentrantGuest.hpp"
#include "SpecEngine.hpp"
#include "StateTrace.hpp"
#include "SteppingHandler.hpp"
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/ExecutionEngine.hpp>

using isoline::spectest::PlantedFault;
using isoline::spectest::SpecEngine;
using isoline::spectest::StateTrace;
using isoline::spectest::SteppingOptions;
using isoline::spectest::SteppingPlant;
using isoline::spectest::TraceOptions;
using isoline::spectest::testing::ReentrantGuest;
using isoline::spectest::testing::reentrantModules;

TEST_CASE("SteppingHandler.isShownWhatTheEngineHolds")
{
    // What a client reads through PausedGuest, host frames between the invocations included, is what the
    // engine shows, which StateTrace.debugCodeShowsTheInvocationsBelow compares with the reference
    // interpreter for the same guests; and stepping changes no outcome.
    for (auto const collector: { "copying", "stress" })
        for (auto const& module: reentrantModules())
            for (auto const dispatch: isoline::interpreter::availableDispatches())
            {
                CAPTURE(collector, module, static_cast<int>(dispatch));
                auto const engine = SpecEngine {
                    .row = isoline::api::engines::rowOf(isoline::runtime::ExecutionEngine::Interpreter),
                    .dispatch = dispatch,
                    .debugCode = isoline::runtime::DebugCode::Emitted,
                    .collector = isoline::spectest::collectorNamed(collector)->factory
                };
                auto trace = StateTrace { TraceOptions {} };
                auto alone = ReentrantGuest { module, engine, &trace };
                auto const expected = alone.callEverything();
                auto stepped = ReentrantGuest { module, engine, nullptr };
                CHECK(stepped.callEverything() == expected);
                CHECK(stepped.handler().wrong() == std::nullopt);
                // It stopped at every instruction, and at the traps.
                CHECK(stepped.handler().counts().instructions == trace.stops());
                CHECK(stepped.handler().counts().throws > 0);
                CHECK(stepped.handler().counts().traps > 0);
                // Under the stress collector each of those stops collected, once there was an object.
                if (std::string_view { collector } == "stress")
                    CHECK(stepped.collections() > stepped.handler().counts().instructions / 2);
            }
}

TEST_CASE("SteppingHandler.findsWhatIsPlanted")
{
    auto const module = reentrantModules().front();
    auto const engine =
        SpecEngine { .row = isoline::api::engines::rowOf(isoline::runtime::ExecutionEngine::Interpreter),
                     .debugCode = isoline::runtime::DebugCode::Emitted };
    auto const handlerWith = [&](std::optional<SteppingPlant> plant) {
        auto guest = ReentrantGuest { module, engine, nullptr, SteppingOptions { .plant = plant } };
        std::ignore = guest.callEverything();
        return std::pair { guest.handler().counts(), guest.handler().wrong() };
    };
    auto const [counts, wrong] = handlerWith(std::nullopt);
    CHECK(wrong == std::nullopt);
    constexpr auto Stop = uint64_t { 40 };
    auto const [fewer, unseen] = handlerWith(SteppingPlant { .fault = PlantedFault::LostStop, .stop = Stop });
    CHECK(unseen == std::nullopt);
    CHECK(counts.entries > 1);
    auto const entered = handlerWith(SteppingPlant { .fault = PlantedFault::LostEntry, .stop = 0 }).first;
    CHECK(entered.entries == counts.entries - 1);
    CHECK(fewer.instructions == counts.instructions - 1);
    auto const value = handlerWith(SteppingPlant { .fault = PlantedFault::WrongValue, .stop = Stop }).second;
    REQUIRE(value.has_value());
    CHECK(value->starts_with("stop 40: local 0 of frame 0"));
    auto const reason =
        handlerWith(SteppingPlant { .fault = PlantedFault::WrongReason, .stop = Stop }).second;
    CHECK(reason == "stop 40: a throw is reported where there is none");
}
