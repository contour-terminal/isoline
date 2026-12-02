// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>
#include <core/cli/App.hpp>
#include <core/cli/CLI.hpp>

#include <iosfwd>
#include <span>
#include <string_view>

#include <isoline/cli/FileAccess.hpp>
#include <isoline/cli/ToolRuntime.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/text/TextLimits.hpp>

namespace isoline::cli
{

/// The `isoline` command: one ::core::cli command per verb row, each taking its input as an operand
/// and the options its row names (VerbRow::options; `-o`/`--output` where its OutputRule requires it),
/// beside core-cpp's `version` and `license` and its own `help`, which ends with the exit statuses.
///
/// Options may come before or after the input (`isoline compile app.wat -o app.wasm`); see
/// parseVerbArguments(). A verb's task runs on the ToolRuntime's loop to completion. Every exit status
/// is an ExitCode: a command line that does not parse, or names no verb, is a Refusal::CommandLine and
/// prints the usage to the diagnostics, and an exception is reported there too
/// (failureOfCurrentException()).
class IsolineApp final: public ::core::cli::App
{
  public:
    /// Where the tool reaches files and reports, and what it runs on.
    struct Streams
    {
        std::ostream& output;      ///< Where the help and what a verb answers (`run`'s results) go.
        std::ostream& diagnostics; ///< Where failures and the usage text of a wrong command line go.
    };

    /// The tool, reaching files through @p files and running verbs on @p runtime.
    /// @param environment The process environment; it must outlive the app.
    /// @param files Where verbs read and write; it must outlive the app.
    /// @param streams Where the help and the diagnostics go; they must outlive the app.
    /// @param runtime What verbs' tasks run on; it must outlive the app.
    /// @param cpuProbe The CPU features compiled code may use; it must outlive the app.
    /// @param limits The limits of text every verb runs with.
    /// @param verbs The verbs: Verbs in the tool. It must outlive the app.
    IsolineApp(::core::Environment const& environment,
               IFileAccess& files,
               Streams streams,
               ToolRuntime& runtime,
               execution::ICpuFeatureProbe const& cpuProbe,
               text::TextLimits limits,
               std::span<VerbRow const> verbs);

    /// The command line syntax: the root `isoline`, its verbs and core-cpp's own commands.
    /// @return The syntax.
    [[nodiscard]] ::core::cli::Command parameterDefinition() const override;

    /// Parses the command line and runs the verb it names; core-cpp's own commands run in App::run.
    /// @param argc The argument count.
    /// @param argv The arguments, the program's name first.
    /// @return An ExitCode's value.
    int run(int argc, char const* argv[]) override;

  private:
    /// Runs one of core-cpp's own commands (`version`, `license`) through App::run.
    /// @param argc The argument count.
    /// @param argv The arguments, the program's name first.
    /// @return Success's value, or InternalError's exit code's where App::run failed.
    [[nodiscard]] int builtInCommand(int argc, char const* argv[]);

    /// Runs a verb with the tokens after its name.
    /// @param verb The verb's row.
    /// @param tokens Its tokens.
    /// @return The ExitCode's value.
    [[nodiscard]] int runVerb(VerbRow const& verb, std::span<std::string_view const> tokens);

    /// Writes the help: the syntax, then every exit status and what it means (Refusals).
    /// @return Success's value.
    [[nodiscard]] int help() const;

    /// Reports a wrong command line, with the usage text.
    /// @param message What is wrong.
    /// @return Refusal::CommandLine's exit code's value.
    [[nodiscard]] int refuseCommandLine(std::string_view message) const;

    IFileAccess& _files;                          ///< Where verbs read and write.
    std::ostream& _output;                        ///< Where the help goes.
    std::ostream& _diagnostics;                   ///< Where failures go.
    ToolRuntime& _runtime;                        ///< What verbs run on.
    execution::ICpuFeatureProbe const& _cpuProbe; ///< The CPU features compiled code may use.
    text::TextLimits _limits;                     ///< The limits of text.
    std::span<VerbRow const> _verbs;              ///< The verbs.
};

} // namespace isoline::cli
