// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <span>
#include <string>
#include <vector>

#include "SpecEngine.hpp"
#include <isoline/Features.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/fastinterpreter/Dispatch.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

using isoline::FeatureSet;
using isoline::fastinterpreter::availableDispatches;
using isoline::fastinterpreter::bestDispatch;
using isoline::fastinterpreter::Dispatch;
using isoline::runtime::ExecutionEngine;
using isoline::runtime::ExecutionMode;
using isoline::spectest::parseOptions;
using isoline::spectest::SpecEngine;

namespace
{

/// The options of a command line, as main() hands them over.
[[nodiscard]] auto parsed(std::vector<char const*> const& arguments)
{
    return parseOptions(std::span { arguments });
}

} // namespace

TEST_CASE("SpecEngine.optionsNameTheEngine")
{
    auto const* const fastRow = isoline::api::engines::rowOf(ExecutionEngine::Fast);
    auto const reference = parsed({ "--features", "wasm3" });
    REQUIRE(reference.has_value());
    CHECK(reference->features == FeatureSet::wasm3());
    CHECK(reference->engine.row->engine == ExecutionEngine::Reference);
    auto const named = parsed({ "--engine", "reference", "--features", "all" });
    REQUIRE(named.has_value());
    CHECK(named->features == FeatureSet::all());
    CHECK(named->engine.row->engine == ExecutionEngine::Reference);
    auto const fast = parsed({ "--features", "wasm3", "--engine", "fast" });
    REQUIRE(fast.has_value());
    CHECK(fast->engine == SpecEngine { .row = fastRow, .dispatch = bestDispatch() });
    for (auto const dispatch: availableDispatches())
    {
        auto const* const name = dispatch == Dispatch::Switch ? "switch" : "tailcall";
        auto const chosen = parsed({ "--dispatch", name, "--engine", "fast", "--features", "wasm3" });
        REQUIRE(chosen.has_value());
        CHECK(chosen->engine == SpecEngine { .row = fastRow, .dispatch = dispatch });
    }
}

TEST_CASE("SpecEngine.optionsNameTheMode")
{
    // The compiled engine runs in either mode, production unless named; --mode names it for any engine.
    auto const* const compiledRow = isoline::api::engines::rowOf(ExecutionEngine::Compiled);
    auto const production = parsed({ "--features", "wasm3", "--engine", "compiled" });
    REQUIRE(production.has_value());
    CHECK(production->engine.row == compiledRow);
    CHECK(production->engine.mode == ExecutionMode::Production);
    auto const deterministic =
        parsed({ "--mode", "deterministic", "--engine", "compiled", "--features", "all" });
    REQUIRE(deterministic.has_value());
    CHECK(deterministic->engine.row == compiledRow);
    CHECK(deterministic->engine.mode == ExecutionMode::Deterministic);
    auto const named = parsed({ "--features", "wasm3", "--mode", "production" });
    REQUIRE(named.has_value());
    CHECK(named->engine.mode == ExecutionMode::Production);
    CHECK(isoline::spectest::modeNamed("deterministic") == ExecutionMode::Deterministic);
    CHECK_FALSE(isoline::spectest::modeNamed("relaxed").has_value());
}

TEST_CASE("SpecEngine.refusesWhatNamesNoRun")
{
    for (auto const& arguments: std::to_array<std::vector<char const*>>({
             {},
             { "--engine", "fast" },
             { "--features" },
             { "--features", "wasm4" },
             { "--features", "wasm3", "--engine", "jit" },
             { "--features", "wasm3", "--dispatch", "computed" },
             { "--features", "wasm3", "--dispatch", "switch" },
             { "--features", "wasm3", "--engine", "reference", "--dispatch", "switch" },
             { "--features", "wasm3", "--features", "all" },
             { "--features", "wasm3", "--engine", "fast", "--engine", "fast" },
             { "--features", "wasm3", "--engine", "fast", "--dispatch", "switch", "--dispatch", "switch" },
             { "--features", "wasm3", "--fast" },
             { "--features", "wasm3", "--mode", "relaxed" },
             { "--features", "wasm3", "--mode", "production", "--mode", "production" },
             { "--features", "wasm3", "--engine", "compiled", "--dispatch", "switch" },
         }))
    {
        INFO(arguments.size() << " arguments");
        CHECK_FALSE(parsed(arguments).has_value());
    }
}
