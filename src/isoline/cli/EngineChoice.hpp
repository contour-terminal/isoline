// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <isoline/api/Engine.hpp>
#include <isoline/cli/FeatureChoices.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/text/TextLimits.hpp>

// The engine a verb that runs code runs it on, from its options: the one place a command line becomes an
// api::EngineConfig.
namespace isoline::cli
{

/// The engine `--engine` names: as given, else the fastest this host runs (api::bestExecutionEngine()).
/// @param arguments A verb's arguments; `--engine`, where given, is one of EngineChoiceNames, which
///        parseVerbArguments() checked.
/// @return The engine.
[[nodiscard]] api::ExecutionEngine engineOf(VerbArguments const& arguments);

/// The configuration of the engine a verb runs its input on.
///
/// The proposals are those `--features` names, narrowed for the compiled engine to the language its
/// compiler covers (compiler::compiledFeatures()), whose CPU features are @p cpuProbe's: compiled code
/// uses what this host has. A module is loaded within the limits of text, as `compile` makes one.
/// @param arguments The verb's arguments: `--engine`.
/// @param features What `--features` chose.
/// @param limits The limits of text: the largest module (maxModuleBytes).
/// @param cpuProbe The CPU features compiled code may use.
/// @return The configuration.
[[nodiscard]] api::EngineConfig engineConfigFrom(VerbArguments const& arguments,
                                                 FeatureChoice features,
                                                 text::TextLimits const& limits,
                                                 execution::ICpuFeatureProbe const& cpuProbe);

} // namespace isoline::cli
