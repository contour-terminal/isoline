// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>

#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineChoice.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/cli/FeatureChoices.hpp>
#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/text/TextLimits.hpp>

// The engine a verb that runs code runs it on, from its options: the one place a command line becomes an
// api::EngineChoiceRequest.
namespace isoline::cli
{

/// The engine `--engine` names: as given, else the fastest this host runs (api::bestExecutionEngine()).
/// @param arguments A verb's arguments; `--engine`, where given, is one of EngineChoiceNames, which
///        parseVerbArguments() checked.
/// @return The engine.
[[nodiscard]] api::ExecutionEngine engineOf(VerbArguments const& arguments);

/// The configuration of the engine a verb runs its input on, and its identity's inputs: the verb's options
/// parsed into an api::EngineChoiceRequest, which api::chooseEngine() turns into the configuration, so that
/// the tool and every embedder choose an engine one way.
///
/// `--cpu-features native` is the host's (the environment's probe), `baseline` none. `--bounds
/// guard-pages` asks the environment for the process's one fault handler, which explicit bounds never ask
/// for. A module is loaded within the limits of text, as `compile` makes one.
/// @param arguments The verb's arguments: `--engine`, `--mode`, `--bounds` and `--cpu-features`.
/// @param features What `--features` chose.
/// @param limits The limits of text: the largest module (maxModuleBytes).
/// @param environment The CPU and page-size probes and the fault handler it reads.
/// @return The choice; or CommandLine for guard pages on an engine other than the compiled one,
///         EngineRefused for a fault handler that cannot be installed.
[[nodiscard]] std::expected<api::EngineChoice, Failure> engineConfigFrom(VerbArguments const& arguments,
                                                                         FeatureChoice features,
                                                                         text::TextLimits const& limits,
                                                                         ToolEnvironment& environment);

/// The configuration of the engine @p identity names, for running an object (`run app.isoline`): the
/// engine that made the object, whatever options the command line leaves unsaid. An option that is given
/// and says otherwise than the identity is a conflict.
/// @param identity The identity recorded in the object.
/// @param features What `--features` chose.
/// @param arguments The verb's arguments; those of `--engine`, `--mode`, `--bounds`, `--cpu-features` and
///        `--features` that are given must agree with @p identity.
/// @param limits The limits of text: the largest module (maxModuleBytes).
/// @param environment The CPU and page-size probes and the fault handler it reads.
/// @return The choice, whose identity is @p identity; or CommandLine for an option that conflicts with it
///         or an identity that is no compiled engine's, EngineRefused for an identity this host or build
///         cannot honour (api::chooseEngine()) or a fault handler that cannot be installed.
[[nodiscard]] std::expected<api::EngineChoice, Failure> engineConfigFrom(api::EngineIdentity const& identity,
                                                                         FeatureChoice features,
                                                                         VerbArguments const& arguments,
                                                                         text::TextLimits const& limits,
                                                                         ToolEnvironment& environment);

} // namespace isoline::cli
