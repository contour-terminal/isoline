// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/EngineChoice.hpp>

#include <algorithm>
#include <optional>
#include <utility>

#include <isoline/HostTarget.hpp>
#include <isoline/api/RunnableHere.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/execution/CompiledExecutor.hpp>

namespace isoline::api
{

namespace
{
    /// Raises the compiled engine's native stack to what the deterministic mode needs: it must cover the
    /// store limits' static frames, which the default does not, and the engine refuses less.
    /// @param config The compiled engine's configuration, its mode and store limits chosen.
    void coverDeterministicStack(EngineConfig& config) noexcept
    {
        if (auto const rule = execution::hostFrameRule(); rule && config.mode == ExecutionMode::Deterministic)
            config.nativeStackBytes =
                std::max(config.nativeStackBytes, execution::requiredNativeStack(*rule, config.store));
    }

    /// Gives @p config guard pages laid out as @p layout, with the process's handler.
    /// @param config The compiled engine's configuration.
    /// @param layout The layout.
    /// @param faultHandlers Where the handler comes from.
    /// @return Nothing; or FaultHandlerUnavailable.
    std::expected<void, EngineChoiceFailure> useGuardPages(EngineConfig& config,
                                                           runtime::MemoryLayout const& layout,
                                                           IFaultHandlerProvider& faultHandlers)
    {
        auto handler = faultHandlers.handler();
        if (!handler)
            return std::unexpected { EngineChoiceFailure {
                .reason = EngineChoiceError::FaultHandlerUnavailable, .handlerError = handler.error() } };
        config.guardPages = GuardPageMode { .layout = layout, .faultHandler = *std::move(handler) };
        return {};
    }

    /// Finishes @p config into a choice.
    /// @param config The configuration.
    /// @return The choice with config's identity inputs.
    EngineChoice finished(EngineConfig config)
    {
        auto const inputs = config.identityInputs();
        return EngineChoice { .inputs = inputs, .config = std::move(config) };
    }
} // namespace

FeatureSet compiledPart(FeatureSet chosen) noexcept
{
    for (auto const& row: compiler::CompilerFeatureTable)
        if (row.support != compiler::CompilerSupport::Compiled)
            chosen = chosen.without(row.feature);
    return chosen;
}

std::expected<EngineChoice, EngineChoiceFailure> chooseEngine(EngineChoiceRequest const& request,
                                                              EngineChoiceEnvironment const& environment)
{
    auto const guardPages = request.bounds == BoundsChoice::GuardPages;
    if (guardPages && request.engine != ExecutionEngine::Compiled)
        return std::unexpected { EngineChoiceFailure {
            .reason = EngineChoiceError::GuardPagesNeedCompiledEngine } };
    auto config = EngineConfig { .features = request.features,
                                 .engine = request.engine,
                                 .dispatch = request.dispatch,
                                 .mode = request.mode,
                                 .load = request.load,
                                 .profilerOutput = request.profilerOutput,
                                 .profilerSink = request.profilerSink };
    if (config.engine == ExecutionEngine::Compiled)
    {
        config.features = compiledPart(config.features);
        config.cpuFeatures = request.cpuFeatures == CpuFeatureChoice::Baseline
                                 ? compiler::machine::CpuFeatures {}
                                 : environment.cpuProbe.features();
        coverDeterministicStack(config);
        if (guardPages)
            if (auto used = useGuardPages(config,
                                          runtime::layoutOf(hostLayoutRow(),
                                                            config.store.maxMemoryBytes,
                                                            environment.pageSizeProbe.pageSize()),
                                          environment.faultHandlers);
                !used)
                return std::unexpected { used.error() };
    }
    return finished(std::move(config));
}

std::expected<EngineChoice, EngineChoiceFailure> chooseEngine(EngineIdentity const& identity,
                                                              LoadLimits const& load,
                                                              EngineChoiceEnvironment const& environment)
{
    auto const refusal = [](EngineChoiceError reason) {
        return std::unexpected { EngineChoiceFailure { .reason = reason } };
    };
    if (identity.engine != ExecutionEngine::Compiled)
        return refusal(EngineChoiceError::IdentityNotCompiled);
    if (identity.target.architecture != HostArchitecture.value_or(InterpretedTarget.architecture)
        || identity.target.abi != HostOperatingSystemAbi)
        return refusal(EngineChoiceError::IdentityNotThisHost);
    if (!identity.features.checkPrerequisites().has_value()
        || !compiler::compiledFeatures().includes(identity.features))
        return refusal(EngineChoiceError::IdentityFeaturesNotCompiled);
    if (identity.guardLayout && !layoutFitsPages(*identity.guardLayout, environment.pageSizeProbe.pageSize()))
        return refusal(EngineChoiceError::IdentityLayoutNotThisHost);
    auto config = EngineConfig { .features = identity.features,
                                 .engine = identity.engine,
                                 .mode = identity.mode,
                                 .load = load,
                                 .cpuFeatures = identity.target.features,
                                 .compile = identity.compileLimits,
                                 .spectre = identity.spectre };
    coverDeterministicStack(config);
    if (identity.guardLayout)
        if (auto used = useGuardPages(config, *identity.guardLayout, environment.faultHandlers); !used)
            return std::unexpected { used.error() };
    return finished(std::move(config));
}

} // namespace isoline::api
