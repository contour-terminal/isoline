// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/EngineChoice.hpp>

#include <format>
#include <string_view>
#include <utility>

#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineChoice.hpp>
#include <isoline/cli/FeatureChoices.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/VerbSupport.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/text/TextLimits.hpp>

namespace isoline::cli
{

namespace
{
    /// Whether `--mode` asked for the deterministic mode; parseVerbArguments() refused every value outside
    /// the row's choices.
    /// @param arguments The verb's arguments.
    /// @return The mode `--mode` names, production when not given.
    api::ExecutionMode modeOf(VerbArguments const& arguments)
    {
        return arguments.value(VerbOption::Mode) == "deterministic" ? api::ExecutionMode::Deterministic
                                                                    : api::ExecutionMode::Production;
    }

    /// @param arguments The verb's arguments.
    /// @return The bounds `--bounds` names, explicit when not given.
    api::BoundsChoice boundsOf(VerbArguments const& arguments)
    {
        return arguments.value(VerbOption::Bounds) == "guard-pages" ? api::BoundsChoice::GuardPages
                                                                    : api::BoundsChoice::Explicit;
    }

    /// @param arguments The verb's arguments.
    /// @return The CPU features `--cpu-features` names, the host's when not given.
    api::CpuFeatureChoice cpuFeaturesOf(VerbArguments const& arguments)
    {
        return arguments.value(VerbOption::CpuFeatures) == "baseline" ? api::CpuFeatureChoice::Baseline
                                                                      : api::CpuFeatureChoice::Native;
    }

    /// @param environment The tool's environment.
    /// @return The part of it that choosing an engine reads.
    api::EngineChoiceEnvironment choiceEnvironmentOf(ToolEnvironment& environment) noexcept
    {
        return api::EngineChoiceEnvironment { .cpuProbe = environment.cpuProbe,
                                              .pageSizeProbe = environment.pageSizeProbe,
                                              .faultHandlers = environment.faultHandlers };
    }

    /// Why a fault handler could not be had, in words.
    /// @param error The handler's reason.
    /// @return What it says.
    std::string_view describe(execution::FaultHandlerError error) noexcept
    {
        switch (error)
        {
            case execution::FaultHandlerError::AlreadyInstalled:
                return "another handler is installed already";
            case execution::FaultHandlerError::InstallRefused: return "the system refused the interception";
            case execution::FaultHandlerError::NoHostTarget: return "no backend generates code for this host";
        }
        return "unknown reason"; // uncovered(exhaustive-switch)
    }

    /// The failure of a refused choice.
    /// @param failure Why api::chooseEngine() refused.
    /// @param input The input's path.
    /// @return The refusal with its message.
    Failure failureOf(api::EngineChoiceFailure const& failure, std::string_view input)
    {
        switch (failure.reason)
        {
            case api::EngineChoiceError::GuardPagesNeedCompiledEngine:
                return Failure { .refusal = Refusal::CommandLine,
                                 .message = std::format(
                                     "{}: error: --bounds guard-pages needs --engine compiled", input) };
            case api::EngineChoiceError::FaultHandlerUnavailable:
                return Failure { .refusal = Refusal::EngineRefused,
                                 .message = std::format("{}: error: guard pages need a fault handler, which "
                                                        "cannot be installed here: {}",
                                                        input,
                                                        describe(failure.handlerError.value_or(
                                                            execution::FaultHandlerError::InstallRefused))) };
            case api::EngineChoiceError::IdentityNotCompiled:
                return Failure { .refusal = Refusal::EngineRefused,
                                 .message = std::format(
                                     "{}: error: the object's engine is not the compiled one", input) };
            case api::EngineChoiceError::IdentityNotThisHost:
                return Failure {
                    .refusal = Refusal::EngineRefused,
                    .message =
                        std::format("{}: error: the object was made for another architecture or ABI", input)
                };
            case api::EngineChoiceError::IdentityFeaturesNotCompiled:
                return Failure { .refusal = Refusal::EngineRefused,
                                 .message = std::format("{}: error: the object needs proposals this build "
                                                        "does not compile",
                                                        input) };
            case api::EngineChoiceError::IdentityLayoutNotThisHost:
                return Failure { .refusal = Refusal::EngineRefused,
                                 .message = std::format("{}: error: the object's guard-page layout does not "
                                                        "fit this host's page size",
                                                        input) };
            // uncovered-begin(debug-code-not-asked-for)
            case api::EngineChoiceError::DebugCodeNeedsInterpreter:
                return Failure { .refusal = Refusal::CommandLine,
                                 .message =
                                     std::format("{}: error: debug code needs --engine interpreter", input) };
                // uncovered-end(debug-code-not-asked-for)
        }
        // uncovered-begin(unreachable)
        std::unreachable();
    }
    // uncovered-end(unreachable)

    /// The failure of an option that says otherwise than an object's identity.
    /// @param option The option's name.
    /// @param input The input's path.
    /// @return CommandLine, naming the option.
    Failure conflict(std::string_view option, std::string_view input)
    {
        return Failure { .refusal = Refusal::CommandLine,
                         .message = std::format("{}: error: {} conflicts with the engine the object was made "
                                                "for",
                                                input,
                                                option) };
    }

    /// @param chosen What api::chooseEngine() made.
    /// @param environment The tool's environment.
    /// @param input The input's path.
    /// @return The choice, its engine to prepare threads with the environment's alternate signal stack; or
    ///         the refusal as the tool words it.
    std::expected<api::EngineChoice, Failure> finishedChoice(
        std::expected<api::EngineChoice, api::EngineChoiceFailure> chosen,
        ToolEnvironment const& environment,
        std::string_view input)
    {
        if (!chosen)
            return std::unexpected { failureOf(chosen.error(), input) };
        chosen->config.alternateStack = environment.alternateStack;
        return std::move(*chosen);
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

std::expected<api::EngineChoice, Failure> engineConfigFrom(VerbArguments const& arguments,
                                                           FeatureChoice features,
                                                           text::TextLimits const& limits,
                                                           ToolEnvironment& environment,
                                                           runtime::StoreLimits const& store)
{
    auto const request =
        api::EngineChoiceRequest { .features = featuresOf(features),
                                   .engine = engineOf(arguments),
                                   .mode = modeOf(arguments),
                                   .bounds = boundsOf(arguments),
                                   .cpuFeatures = cpuFeaturesOf(arguments),
                                   .load = api::LoadLimits { .maxModuleBytes = limits.maxModuleBytes },
                                   .store = store };
    return finishedChoice(
        api::chooseEngine(request, choiceEnvironmentOf(environment)), environment, arguments.input);
}

std::expected<api::EngineChoice, Failure> engineConfigFrom(api::EngineIdentity const& identity,
                                                           FeatureChoice features,
                                                           VerbArguments const& arguments,
                                                           text::TextLimits const& limits,
                                                           ToolEnvironment& environment)
{
    auto const& input = arguments.input;
    if (arguments.option(VerbOption::Engine) && engineOf(arguments) != identity.engine)
        return std::unexpected { conflict("--engine", input) };
    if (arguments.option(VerbOption::Features)
        && api::compiledPart(featuresOf(features)) != identity.features)
        return std::unexpected { conflict("--features", input) };
    if (arguments.option(VerbOption::Mode) && modeOf(arguments) != identity.mode)
        return std::unexpected { conflict("--mode", input) };
    if (arguments.option(VerbOption::Bounds)
        && (boundsOf(arguments) == api::BoundsChoice::GuardPages) != identity.guardLayout.has_value())
        return std::unexpected { conflict("--bounds", input) };
    // An identity names only the CPU features a lowering reads (isoline#108), so `native` is compared by
    // those: the probe's other features never reach an identity, and the host that compiled an object must
    // not refuse it.
    if (arguments.option(VerbOption::CpuFeatures)
        && identity.target.features
               != (cpuFeaturesOf(arguments) == api::CpuFeatureChoice::Baseline
                       ? compiler::machine::CpuFeatures {}
                       : compiler::machine::readByLowering(environment.cpuProbe.features())))
        return std::unexpected { conflict("--cpu-features", input) };
    return finishedChoice(api::chooseEngine(identity,
                                            api::LoadLimits { .maxModuleBytes = limits.maxModuleBytes },
                                            choiceEnvironmentOf(environment)),
                          environment,
                          input);
}

} // namespace isoline::cli
