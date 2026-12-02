// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/IsolineApp.hpp>

#include <core/Environment.hpp>
#include <core/cli/App.hpp>
#include <core/cli/CLI.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <ostream>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/Version.hpp>
#include <isoline/cli/FeatureChoices.hpp>
#include <isoline/cli/FileAccess.hpp>
#include <isoline/cli/ToolRuntime.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/text/TextLimits.hpp>

namespace isoline::cli
{

namespace
{
    namespace corecli = ::core::cli;

    /// The program's name, the root of every parameter key.
    constexpr auto AppName = std::string_view { "isoline" };

    /// The command that shows the help, which the app answers itself: core-cpp's would end before the
    /// exit statuses.
    constexpr auto HelpCommand = std::string_view { "help" };

    /// The width the usage text is laid out in.
    constexpr auto UsageWidth = 80U;

    /// The FeatureChoices row named @p name. parseVerbArguments() refused every name outside the option
    /// row's choices, which are FeatureChoices' names, so only the rows before the last are searched: a
    /// name none of them has is the last row's.
    /// @param name A `--features` value, one of FeatureChoiceNames.
    /// @return Its choice.
    FeatureChoice featureChoiceNamed(std::string_view name)
    {
        auto const earlier = std::span { FeatureChoices }.first(FeatureChoices.size() - 1);
        auto const index =
            std::ranges::distance(earlier.begin(), std::ranges::find(earlier, name, &FeatureChoiceRow::name));
        return FeatureChoices[static_cast<std::size_t>(index)].choice;
    }

    /// The help's style: plain text, without colors or links.
    corecli::HelpDisplayStyle plainStyle()
    {
        auto style = corecli::HelpDisplayStyle {};
        style.colors.reset();
        style.hyperlink = false;
        return style;
    }

    /// The library's version, as `major.minor.patch`.
    std::string versionText()
    {
        auto const current = version();
        return std::format("{}.{}.{}", current.major, current.minor, current.patch);
    }
} // namespace

IsolineApp::IsolineApp(::core::Environment const& environment,
                       IFileAccess& files,
                       Streams streams,
                       ToolRuntime& runtime,
                       execution::ICpuFeatureProbe const& cpuProbe,
                       text::TextLimits limits,
                       std::span<VerbRow const> verbs):
    App { environment, std::string { AppName }, "Isoline", versionText(), "Apache-2.0" },
    _files { files },
    _output { streams.output },
    _diagnostics { streams.diagnostics },
    _runtime { runtime },
    _cpuProbe { cpuProbe },
    _limits { limits },
    _verbs { verbs }
{
}

corecli::Command IsolineApp::parameterDefinition() const
{
    auto root = corecli::Command {
        .name = AppName,
        .helpText = "Isoline, a WebAssembly runtime.",
        .children = {
            corecli::Command { .name = HelpCommand, .helpText = "Shows this help and the exit statuses." },
            corecli::Command { .name = "version", .helpText = "Shows the version." },
            corecli::Command { .name = "license", .helpText = "Shows the licenses of Isoline and its parts." },
        },
    };
    for (auto const& verb: _verbs)
        root.children.push_back(corecli::Command {
            .name = verb.name,
            .helpText = verb.help,
            .options = verbOptionList(verb.options, {}),
            .verbatim = verbOperand(syntaxOf(verb)),
        });
    return root;
}

int IsolineApp::run(int argc, char const* argv[])
{
    // Every exception, out of memory included, ends the run with its ExitCode and a line in the
    // diagnostics, not with App::run's EXIT_FAILURE on std::cerr.
    try
    {
        // Parsed here first, so that a wrong command line exits with its ExitCode rather than with
        // App::run's EXIT_FAILURE (1), which is no code of the tool's band.
        auto const syntax = parameterDefinition();
        auto const parsed = corecli::parse(syntax, argc, argv);
        if (!parsed)
            return refuseCommandLine(parsed.error().message);
        auto const chosen = std::ranges::find_if(syntax.children, [&](corecli::Command const& command) {
            return parsed->get<bool>(std::format("{}.{}", AppName, command.name));
        });
        if (chosen == syntax.children.end())
            return refuseCommandLine("no verb given");
        if (chosen->name == HelpCommand)
            return help();
        // A verb's command line is parsed by parseVerbArguments(), from the tokens after its name, which
        // is argv[1]: the root takes no options.
        auto const verb = std::ranges::find(_verbs, chosen->name, &VerbRow::name);
        if (verb == _verbs.end())
            return builtInCommand(argc, argv);
        auto tokens = std::vector<std::string_view> {};
        for (auto const index: std::views::iota(2, argc))
            tokens.emplace_back(argv[index]);
        return runVerb(*verb, tokens);
    }
    catch (...)
    {
        auto const failure = failureOfCurrentException(AppName);
        _diagnostics << failure.message << '\n';
        return static_cast<int>(exitCodeOf(failure.refusal));
    }
}

int IsolineApp::builtInCommand(int argc, char const* argv[])
{
    // core-cpp's App answers `version` and `license`. Its EXIT_FAILURE, for an exception it caught and
    // reported on std::cerr itself, is no code of the band: the run ends as an internal error does.
    if (App::run(argc, argv) == EXIT_SUCCESS)
        return static_cast<int>(ExitCode::Success);
    return static_cast<int>(exitCodeOf(Refusal::InternalError));
}

int IsolineApp::runVerb(VerbRow const& verb, std::span<std::string_view const> tokens)
{
    // Not ::core::cli's own verb parse, which reads every token after the input as an operand: options
    // after the input are a workaround until contour-terminal/core-cpp#106 (see parseVerbArguments()).
    auto arguments = parseVerbArguments(syntaxOf(verb), tokens);
    if (!arguments)
        return refuseCommandLine(arguments.error());
    if (verb.output == OutputRule::Required)
    {
        auto const& output = arguments->option(VerbOption::Output);
        if (!output)
            return refuseCommandLine("no output given (-o, --output)");
        if (output->empty())
            return refuseCommandLine("the output is empty (-o, --output)");
    }
    auto const context = VerbContext { .files = _files,
                                       .output = _output,
                                       .diagnostics = _diagnostics,
                                       .cpuProbe = _cpuProbe,
                                       .features = featureChoiceNamed(arguments->value(VerbOption::Features)),
                                       .limits = _limits };
    return static_cast<int>(_runtime.run(verb.run(context, std::move(*arguments))));
}

int IsolineApp::help() const
{
    _output << corecli::helpText(parameterDefinition(), plainStyle(), UsageWidth) << "\n  Exit status:\n\n"
            << std::format("    {:>3}  {}\n", static_cast<int>(ExitCode::Success), SuccessMeaning);
    for (auto const& row: Refusals)
        _output << std::format("    {:>3}  {}\n", static_cast<int>(row.exitCode), row.meaning);
    return static_cast<int>(ExitCode::Success);
}

int IsolineApp::refuseCommandLine(std::string_view message) const
{
    _diagnostics << std::format("{}: {}\n\n", AppName, message)
                 << corecli::usageText(parameterDefinition(), plainStyle(), UsageWidth);
    return static_cast<int>(exitCodeOf(Refusal::CommandLine));
}

} // namespace isoline::cli
