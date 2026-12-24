// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/EngineChoice.hpp>

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

#include <isoline/api/EngineUse.hpp>
#include <isoline/api/RunnableHere.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/meta/Check.hpp>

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
            config.nativeStackBytes = std::max(
                config.nativeStackBytes,
                execution::requiredNativeStack(*rule, config.store, compiler::machine::WideValues::No));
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

    /// How a refusal of checkIdentityRunnableHere() reads as chooseEngine()'s.
    struct IdentityRefusalRow
    {
        PrecompiledRefusal refusal; ///< checkIdentityRunnableHere()'s.
        EngineChoiceError reason;   ///< chooseEngine()'s.
    };

    /// Every refusal checkIdentityRunnableHere() gives but MissingCpuFeatures, which chooseEngine() admits.
    constexpr auto IdentityRefusalRows = std::to_array<IdentityRefusalRow>({
        { .refusal = PrecompiledRefusal::NotCompiledEngine,
          .reason = EngineChoiceError::IdentityNotCompiled },
        { .refusal = PrecompiledRefusal::WrongTarget, .reason = EngineChoiceError::IdentityNotThisHost },
        { .refusal = PrecompiledRefusal::UnsupportedFeatures,
          .reason = EngineChoiceError::IdentityFeaturesNotCompiled },
        { .refusal = PrecompiledRefusal::UnalignedGuard,
          .reason = EngineChoiceError::IdentityLayoutNotThisHost },
    });
} // namespace

std::expected<EngineChoice, EngineChoiceFailure> chooseEngine(EngineChoiceRequest const& request,
                                                              EngineChoiceEnvironment const& environment)
{
    auto const guardPages = request.bounds == BoundsChoice::GuardPages;
    if (guardPages && request.engine != ExecutionEngine::Compiled)
        return std::unexpected { EngineChoiceFailure {
            .reason = EngineChoiceError::GuardPagesNeedCompiledEngine } };
    if (!engines::admitsDebugCode(request.engine, request.debugCode))
        return std::unexpected { EngineChoiceFailure { .reason =
                                                           EngineChoiceError::DebugCodeNeedsInterpreter } };
    auto config = EngineConfig { .features = request.features,
                                 .engine = request.engine,
                                 .dispatch = request.dispatch,
                                 .debugCode = request.debugCode,
                                 .mode = request.mode,
                                 .load = request.load,
                                 .store = request.store,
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
    // checkIdentityRunnableHere()'s rules, one row set: each of its refusals but the CPU features' is this
    // function's, which leaves those to a load (EngineUnavailable{MissingCpuFeatures}).
    if (auto const runnable =
            checkIdentityRunnableHere(identity,
                                      HostFacts {
                                          .host = hostTarget(environment.cpuProbe.features()),
                                          .pageSize = environment.pageSizeProbe.pageSize(),
                                          .compiledFeatures = compiler::compiledFeatures(),
                                      });
        !runnable && runnable.error().reason != PrecompiledRefusal::MissingCpuFeatures)
    {
        auto const row =
            std::ranges::find(IdentityRefusalRows, runnable.error().reason, &IdentityRefusalRow::refusal);
        Require(row != IdentityRefusalRows.end());
        return std::unexpected { EngineChoiceFailure { .reason = row->reason } };
    }
    auto config = EngineConfig { .features = identity.features,
                                 .engine = identity.engine,
                                 .mode = identity.mode,
                                 .load = load,
                                 .cpuFeatures = identity.target.features,
                                 .compile = identity.compileLimits,
                                 .spectre = identity.spectre,
                                 .speculationBarrier = identity.speculationBarrier,
                                 .rowContextEntry = identity.rowContextEntry,
                                 .observerPolls = identity.observerPolls };
    coverDeterministicStack(config);
    if (identity.guardLayout)
        if (auto used = useGuardPages(config, *identity.guardLayout, environment.faultHandlers); !used)
            return std::unexpected { used.error() };
    return finished(std::move(config));
}

} // namespace isoline::api
