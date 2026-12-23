// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <vector>

#include "ReentrantGuest.hpp"
#include "SpecEngine.hpp"
#include "StateTrace.hpp"
#include "SteppingHandler.hpp"
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/ExecutionEngine.hpp>

using isoline::spectest::SpecEngine;
using isoline::spectest::StateTrace;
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
                CHECK(stepped.handler().stops() == trace.stops());
                CHECK(stepped.handler().traps() > 0);
            }
}
