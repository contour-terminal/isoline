// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

#include <isoline/api/Engine.hpp>
#include <isoline/cli/EngineChoice.hpp>
#include <isoline/cli/FeatureChoices.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/text/TextLimits.hpp>

using isoline::cli::EngineChoiceNames;
using isoline::cli::engineConfigFrom;
using isoline::cli::engineOf;
using isoline::cli::FeatureChoice;
using isoline::cli::featuresOf;
using isoline::cli::VerbArguments;
using isoline::cli::VerbOption;
using isoline::text::TextLimits;

namespace api = isoline::api;

namespace
{

/// A probe that names one CPU feature set, whatever the host has.
class FixedProbe final: public isoline::execution::ICpuFeatureProbe
{
  public:
    explicit FixedProbe(isoline::compiler::machine::CpuFeatures features) noexcept: _features { features } {}

    [[nodiscard]] isoline::compiler::machine::CpuFeatures features() const noexcept override
    {
        return _features;
    }

  private:
    isoline::compiler::machine::CpuFeatures _features; ///< What it names.
};

/// The arguments of a verb given `--engine @p engine`, or no `--engine` for an empty one.
VerbArguments withEngine(std::string_view engine)
{
    auto arguments = VerbArguments { .input = "a.wasm", .options = {}, .trailing = {} };
    if (!engine.empty())
        arguments.options[static_cast<std::size_t>(VerbOption::Engine)] = std::string { engine };
    return arguments;
}

} // namespace

TEST_CASE("EngineChoice.namesAreTheEngines")
{
    // Every --engine value is an engine's name, as the API spells it, so engineOf() reads each.
    for (auto const name: EngineChoiceNames)
    {
        INFO(name);
        auto const engine = api::parseExecutionEngine(name);
        REQUIRE(engine.has_value());
        CHECK(api::executionEngineName(*engine) == name);
        CHECK(engineOf(withEngine(name)) == *engine);
    }
}

TEST_CASE("EngineChoice.defaultsToTheBestEngine")
{
    CHECK(engineOf(withEngine({})) == api::bestExecutionEngine().engine);
}

TEST_CASE("EngineChoice.configuresTheEngine")
{
    auto const probe = FixedProbe { isoline::compiler::machine::CpuFeatures {} };
    auto const limits = TextLimits { .maxSourceBytes = 1024, .maxModuleBytes = 512 };
    SECTION("an interpreter takes the features as chosen, and no CPU features")
    {
        auto const config = engineConfigFrom(withEngine("interpreter"), FeatureChoice::All, limits, probe);
        CHECK(config.engine == api::ExecutionEngine::Interpreter);
        CHECK(config.features == featuresOf(FeatureChoice::All));
        CHECK_FALSE(config.cpuFeatures.has_value());
        CHECK(config.load.maxModuleBytes == 512);
    }
    SECTION("the compiled engine takes the compiled part of the features, and the probe's CPU features")
    {
        auto const config = engineConfigFrom(withEngine("compiled"), FeatureChoice::All, limits, probe);
        CHECK(config.engine == api::ExecutionEngine::Compiled);
        CHECK(isoline::compiler::compiledFeatures().includes(config.features));
        CHECK(featuresOf(FeatureChoice::All).includes(config.features));
        CHECK(config.features.checkPrerequisites().has_value());
        CHECK(config.cpuFeatures == probe.features());
    }
    SECTION("the compiled part of WebAssembly 3.0 lies within it")
    {
        auto const config = engineConfigFrom(withEngine("compiled"), FeatureChoice::Wasm3, limits, probe);
        CHECK(featuresOf(FeatureChoice::Wasm3).includes(config.features));
        CHECK(isoline::compiler::compiledFeatures().includes(config.features));
    }
}
