// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/IdentityOf.hpp>

#include <optional>

#include <isoline/HostArchitecture.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/EngineUse.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>

namespace isoline::api
{

FeatureSet compiledPart(FeatureSet chosen) noexcept
{
    for (auto const& row: compiler::CompilerFeatureTable)
        if (row.support != compiler::CompilerSupport::Compiled)
            chosen = chosen.without(row.feature);
    return chosen;
}

compiler::machine::TargetDescription hostTarget(compiler::machine::CpuFeatures features) noexcept
{
    return compiler::machine::TargetDescription { .architecture = HostArchitecture.value_or(
                                                      InterpretedTarget.architecture),
                                                  .abi = HostOperatingSystemAbi,
                                                  .features = features };
}

EngineIdentity identityOf(IdentityInputs const& inputs) noexcept
{
    // Exact arity (P8 D2): an input added to IdentityInputs fails to compile here until it is placed.
    auto const& [engine,
                 mode,
                 features,
                 spectre,
                 compileLimits,
                 target,
                 guardLayout,
                 dispatch,
                 observerPolls,
                 speculationBarrier,
                 rowContextEntry] = inputs;
    auto const use = engines::engineUseOf(engine);
    auto const isCompiled = use.compile == engines::CompileUse::Compiled;
    auto const canonical = EngineIdentity {};
    return EngineIdentity {
        .engine = engine,
        .mode = mode,
        .features = isCompiled ? compiledPart(features) : features,
        .spectre = isCompiled ? spectre : canonical.spectre,
        .compileLimits = isCompiled ? compileLimits : canonical.compileLimits,
        .target = isCompiled
                      ? compiler::machine::TargetDescription { .architecture = target.architecture,
                                                               .abi = target.abi,
                                                               .features = compiler::machine::readByLowering(
                                                                   target.features) }
                      : InterpretedTarget,
        .guardLayout = isCompiled ? guardLayout : canonical.guardLayout,
        .dispatch =
            use.dispatch == engines::DispatchUse::Lowered ? std::optional { dispatch } : canonical.dispatch,
        .observerPolls = isCompiled ? observerPolls : canonical.observerPolls,
        .speculationBarrier = isCompiled ? speculationBarrier : canonical.speculationBarrier,
        .rowContextEntry = isCompiled ? rowContextEntry : canonical.rowContextEntry,
    };
}

} // namespace isoline::api
