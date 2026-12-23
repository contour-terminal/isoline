// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/IdentityOf.hpp>

#include <optional>

#include <isoline/HostArchitecture.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/EngineUse.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/RootPolicy.hpp>
#include <isoline/garbagecollection/CollectorTraits.hpp>

namespace isoline::api
{

FeatureSet compiledPart(FeatureSet chosen) noexcept
{
    return compiler::compiledPartOf(compiler::CompilerFeatureTable, chosen);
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
                 rowContextEntry,
                 debugCode] = inputs;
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
        // What the compiled engine's code assumes of the collector and the object layout (P20b Task 25).
        .rootPolicy = isCompiled ? compiler::rootPolicyOf(mode) : canonical.rootPolicy,
        .collectorMoves = isCompiled ? garbagecollection::MovesObjects::Yes : canonical.collectorMoves,
        .collectorBarrier = isCompiled ? garbagecollection::BarrierKind::None : canonical.collectorBarrier,
        .objectLayoutVersion =
            isCompiled ? garbagecollection::ObjectLayoutVersion : canonical.objectLayoutVersion,
        .debugCode = use.debugCode == engines::DebugCodeUse::Lowered ? debugCode : canonical.debugCode,
    };
}

} // namespace isoline::api
