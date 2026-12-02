// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/EngineChoice.hpp>

#include <isoline/api/Engine.hpp>
#include <isoline/cli/FeatureChoices.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/text/TextLimits.hpp>

namespace isoline::cli
{

namespace
{
    /// The proposals of @p chosen that the compiler compiles. Both sets are closed over their
    /// prerequisites, so what they share is too.
    /// @param chosen What `--features` chose.
    /// @return The proposals of @p chosen within compiler::compiledFeatures().
    FeatureSet compiledPart(FeatureSet chosen) noexcept
    {
        for (auto const& row: compiler::CompilerFeatureTable)
            if (row.support != compiler::CompilerSupport::Compiled)
                chosen = chosen.without(row.feature);
        return chosen;
    }
} // namespace

api::ExecutionEngine engineOf(VerbArguments const& arguments)
{
    auto const& given = arguments.option(VerbOption::Engine);
    if (!given)
        return api::bestExecutionEngine().engine;
    // parseVerbArguments() refused every name outside EngineChoiceNames, each of which is an engine's
    // (EngineChoice.namesAreTheEngines); value() throws for one that is not, an internal error.
    return api::parseExecutionEngine(*given).value();
}

api::EngineConfig engineConfigFrom(VerbArguments const& arguments,
                                   FeatureChoice features,
                                   text::TextLimits const& limits,
                                   execution::ICpuFeatureProbe const& cpuProbe)
{
    auto config = api::EngineConfig { .features = featuresOf(features),
                                      .engine = engineOf(arguments),
                                      .load = api::LoadLimits { .maxModuleBytes = limits.maxModuleBytes } };
    if (config.engine == api::ExecutionEngine::Compiled)
    {
        config.features = compiledPart(config.features);
        config.cpuFeatures = cpuProbe.features();
    }
    return config;
}

} // namespace isoline::cli
