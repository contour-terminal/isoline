// SPDX-License-Identifier: Apache-2.0
//
// The engine options of the C API against the C++ engine choice they become: the defaults are the engine
// choice's (as `isoline run` makes them), and an engine made from C options has the identity the engine
// choice gives the same choices, so that the C API and the command line agree on every identity.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <memory>

#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineChoice.hpp>
#include <isoline/c/detail/Engine.hpp>
#include <isoline/c/isoline.h>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/PageSizeProbe.hpp>

namespace
{

using isoline::c::detail::requestOf;

/// Fresh options, owned.
auto newOptions() -> std::unique_ptr<isoline_engine_options_t, decltype(&isoline_engine_options_delete)>
{
    auto* options = static_cast<isoline_engine_options_t*>(nullptr);
    REQUIRE(isoline_engine_options_new(&options) == nullptr);
    return { options, &isoline_engine_options_delete };
}

/// A fault-handler provider for explicit bounds, which never asks it.
class NoFaultHandlers final: public isoline::api::IFaultHandlerProvider
{
  public:
    [[nodiscard]] auto handler() -> isoline::api::FaultHandlerResult override
    {
        return std::unexpected { isoline::execution::FaultHandlerError::InstallRefused };
    }
};

} // namespace

TEST_CASE("EngineOptions.defaultsAreChooseEngineDefaults", "[c][engine]")
{
    auto const options = newOptions();
    auto const request = requestOf(*options);
    auto const expected = isoline::api::EngineChoiceRequest {};
    CHECK(request.features == expected.features);
    // `isoline run` without --engine runs the fastest engine of the host (cli::engineOf()).
    CHECK(request.engine == isoline::api::bestExecutionEngine().engine);
    CHECK(request.mode == expected.mode);
    CHECK(request.bounds == isoline::api::BoundsChoice::Explicit);
    CHECK(request.cpuFeatures == expected.cpuFeatures);
    CHECK(request.load == expected.load);
    for (auto const& row: isoline::runtime::LimitTable)
        CHECK(isoline::runtime::limitValue(request.store, row.limit)
              == isoline::runtime::limitValue(expected.store, row.limit));
    CHECK(request.dispatch == expected.dispatch);
    CHECK(request.profilerOutput == expected.profilerOutput);
    CHECK(request.profilerSink == nullptr);
}

TEST_CASE("EngineOptions.identityMatchesCli", "[c][engine]")
{
    using isoline::api::CpuFeatureChoice;
    using isoline::api::ExecutionEngine;
    using isoline::api::ExecutionMode;
    struct Row
    {
        isoline_execution_engine_t cEngine;
        ExecutionEngine engine;
    };
    constexpr auto Engines = std::to_array<Row>({
        { ISOLINE_EXECUTION_ENGINE_REFERENCE, ExecutionEngine::Reference },
        { ISOLINE_EXECUTION_ENGINE_INTERPRETER, ExecutionEngine::Interpreter },
        { ISOLINE_EXECUTION_ENGINE_COMPILED, ExecutionEngine::Compiled },
    });
    constexpr auto Modes = std::to_array<std::pair<isoline_execution_mode_t, ExecutionMode>>({
        { ISOLINE_EXECUTION_MODE_PRODUCTION, ExecutionMode::Production },
        { ISOLINE_EXECUTION_MODE_DETERMINISTIC, ExecutionMode::Deterministic },
    });
    constexpr auto CpuChoices = std::to_array<std::pair<isoline_cpu_feature_choice_t, CpuFeatureChoice>>({
        { ISOLINE_CPU_FEATURES_HOST_PROBE, CpuFeatureChoice::Native },
        { ISOLINE_CPU_FEATURES_BASELINE, CpuFeatureChoice::Baseline },
    });
    auto const cpuProbe = isoline::execution::HostCpuFeatureProbe {};
    auto const pageSizeProbe = isoline::execution::HostPageSizeProbe {};
    auto faultHandlers = NoFaultHandlers {};
    auto const environment = isoline::api::EngineChoiceEnvironment { .cpuProbe = cpuProbe,
                                                                     .pageSizeProbe = pageSizeProbe,
                                                                     .faultHandlers = faultHandlers };
    auto* const compiledAvailability = isoline_engine_availability(ISOLINE_EXECUTION_ENGINE_COMPILED);
    auto const compiledAvailable = compiledAvailability == nullptr;
    isoline_error_delete(compiledAvailability);
    for (auto const& [cEngine, engine]: Engines)
    {
        if (engine == ExecutionEngine::Compiled && !compiledAvailable)
            continue;
        for (auto const& [cMode, mode]: Modes)
            for (auto const& [cChoice, choice]: CpuChoices)
            {
                CAPTURE(cEngine, cMode, cChoice);
                auto const options = newOptions();
                REQUIRE(isoline_engine_options_set_engine(options.get(), cEngine) == nullptr);
                REQUIRE(isoline_engine_options_set_mode(options.get(), cMode) == nullptr);
                REQUIRE(isoline_engine_options_set_cpu_features(options.get(), cChoice, nullptr, 0)
                        == nullptr);
                auto* cEngineHandle = static_cast<wasm_engine_t*>(nullptr);
                REQUIRE(isoline_engine_new(options.get(), &cEngineHandle) == nullptr);
                auto const owned =
                    std::unique_ptr<wasm_engine_t, decltype(&wasm_engine_delete)> { cEngineHandle,
                                                                                    &wasm_engine_delete };
                // What `isoline aot --engine … --mode … --cpu-features …` chooses (cli::engineConfigFrom()).
                auto const chosen = isoline::api::chooseEngine(
                    isoline::api::EngineChoiceRequest {
                        .engine = engine, .mode = mode, .cpuFeatures = choice },
                    environment);
                REQUIRE(chosen.has_value());
                CHECK(isoline::c::detail::engineOf(*cEngineHandle).identity() == chosen->config.identity());
            }
    }
}
