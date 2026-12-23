// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <span>
#include <string>
#include <vector>

#include "SpecEngine.hpp"
#include <isoline/Features.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/interpreter/DispatchAvailability.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayout.hpp>

using isoline::FeatureSet;
using isoline::interpreter::bestDispatch;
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
    auto const* const interpreterRow = isoline::api::engines::rowOf(ExecutionEngine::Interpreter);
    auto const reference = parsed({ "--features", "wasm3" });
    REQUIRE(reference.has_value());
    CHECK(reference->features == FeatureSet::wasm3());
    CHECK(reference->engine.row->engine == ExecutionEngine::Reference);
    auto const named = parsed({ "--engine", "reference", "--features", "all" });
    REQUIRE(named.has_value());
    CHECK(named->features == FeatureSet::all());
    CHECK(named->engine.row->engine == ExecutionEngine::Reference);
    auto const interpreter = parsed({ "--features", "wasm3", "--engine", "interpreter" });
    REQUIRE(interpreter.has_value());
    CHECK(interpreter->engine == SpecEngine { .row = interpreterRow, .dispatch = bestDispatch() });
    for (auto const& [dispatch, name]: isoline::interpreter::configured::DispatchNames)
    {
        if (!isoline::interpreter::isAvailable(dispatch))
            continue;
        auto const spelled = std::string { name };
        auto const chosen =
            parsed({ "--dispatch", spelled.c_str(), "--engine", "interpreter", "--features", "wasm3" });
        REQUIRE(chosen.has_value());
        CHECK(chosen->engine == SpecEngine { .row = interpreterRow, .dispatch = dispatch });
    }
}

TEST_CASE("SpecEngine.optionsNameTheDebugCode")
{
    using isoline::runtime::DebugCode;
    auto const production = parsed({ "--features", "wasm3", "--engine", "interpreter" });
    REQUIRE(production.has_value());
    CHECK(production->engine.debugCode == DebugCode::Omitted);
    auto const debug =
        parsed({ "--debug-code", "emitted", "--engine", "interpreter", "--features", "wasm3" });
    REQUIRE(debug.has_value());
    CHECK(debug->engine.debugCode == DebugCode::Emitted);
    // An engine without debug code may say so.
    CHECK(parsed({ "--features", "wasm3", "--debug-code", "omitted" }).has_value());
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

TEST_CASE("SpecEngine.optionsNameTheBounds")
{
    // The compiled engine checks explicitly unless --bounds names a published layout's guard pages.
    auto const plain = parsed({ "--features", "wasm3", "--engine", "compiled" });
    REQUIRE(plain.has_value());
    CHECK_FALSE(plain->engine.guardPages.has_value());
    for (auto const& row: isoline::spectest::BoundsNames)
    {
        INFO(row.name);
        auto const named =
            parsed({ "--bounds", row.name.data(), "--engine", "compiled", "--features", "wasm3" });
        REQUIRE(named.has_value());
        CHECK(named->engine.guardPages == row.guardPages);
        CHECK(isoline::spectest::boundsNamed(row.name) == &row);
    }
    CHECK(isoline::spectest::boundsNamed("guard-parity")->guardPages
          == isoline::runtime::LayoutRow::WasmtimeParity);
    CHECK(isoline::spectest::boundsNamed("guard-capped")->guardPages == isoline::runtime::LayoutRow::Capped);
    CHECK(isoline::spectest::boundsNamed("guard") == nullptr);
    // An interpreter may name explicit checks, which it makes anyway.
    CHECK(parsed({ "--features", "wasm3", "--bounds", "explicit" }).has_value());
}

TEST_CASE("SpecEngine.refusesWhatNamesNoRun")
{
    for (auto const& arguments: std::to_array<std::vector<char const*>>({
             {},
             { "--engine", "interpreter" },
             { "--features" },
             { "--features", "wasm4" },
             { "--features", "wasm3", "--engine", "jit" },
             { "--features", "wasm3", "--dispatch", "computed" },
             { "--features", "wasm3", "--dispatch", "switch" },
             { "--features", "wasm3", "--engine", "reference", "--dispatch", "switch" },
             { "--features", "wasm3", "--features", "all" },
             { "--features", "wasm3", "--engine", "interpreter", "--engine", "interpreter" },
             { "--features",
               "wasm3",
               "--engine",
               "interpreter",
               "--dispatch",
               "switch",
               "--dispatch",
               "switch" },
             { "--features", "wasm3", "--engine", "interpreter", "--debug-code", "yes" },
             { "--features", "wasm3", "--debug-code", "emitted" },
             { "--features", "wasm3", "--engine", "compiled", "--debug-code", "emitted" },
             { "--features",
               "wasm3",
               "--engine",
               "interpreter",
               "--debug-code",
               "emitted",
               "--debug-code",
               "emitted" },
             { "--features", "wasm3", "--fast" },
             { "--features", "wasm3", "--mode", "relaxed" },
             { "--features", "wasm3", "--mode", "production", "--mode", "production" },
             { "--features", "wasm3", "--engine", "compiled", "--dispatch", "switch" },
             { "--features", "wasm3", "--engine", "compiled", "--bounds", "guard" },
             { "--features", "wasm3", "--engine", "fast", "--bounds", "guard-parity" },
             { "--features", "wasm3", "--bounds", "guard-capped" },
             { "--features",
               "wasm3",
               "--engine",
               "compiled",
               "--bounds",
               "explicit",
               "--bounds",
               "explicit" },
         }))
    {
        INFO(arguments.size() << " arguments");
        CHECK_FALSE(parsed(arguments).has_value());
    }
}
