// SPDX-License-Identifier: Apache-2.0
#include "FuzzTools.hpp"

#include <core/cli/CLI.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <expected>
#include <format>
#include <iterator>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace isoline::fuzz
{

namespace
{

    /// How many operands of @p tool a command line must give: those before its first Optional one.
    [[nodiscard]] std::size_t requiredOperandsOf(FuzzToolRow const& tool) noexcept
    {
        return static_cast<std::size_t>(
            std::ranges::count(tool.operands, OperandPresence::Required, &FuzzToolOperand::presence));
    }

    /// How @p tool's operands read in its usage text: plain, the last repeatable (`INPUT...`), the optional
    /// ones nested from the first on (`[LANE [ENGINES]]`).
    [[nodiscard]] std::string placeholdersOf(FuzzToolRow const& tool)
    {
        auto text = std::string {};
        auto closing = std::string {};
        for (auto const& operand: tool.operands)
        {
            if (!text.empty())
                text += ' ';
            if (tool.operandCount == OperandCount::TrailingOptional
                && operand.presence == OperandPresence::Optional)
            {
                text += '[';
                closing += ']';
            }
            text += operand.placeholder;
        }
        if (tool.operandCount == OperandCount::AtLeast)
            text += "...";
        return text + closing;
    }

    /// Whether @p given operands are as many as @p tool takes.
    [[nodiscard]] bool operandsFit(FuzzToolRow const& tool, std::size_t given) noexcept
    {
        auto const rows = tool.operands.size();
        switch (tool.operandCount)
        {
            case OperandCount::Exactly: return given == rows;
            case OperandCount::AtLeast: return given >= rows;
            case OperandCount::TrailingOptional: return given >= requiredOperandsOf(tool) && given <= rows;
        }
        return false;
    }

    /// How many operands @p tool takes, as a refusal says it: "exactly 2", "at least 1", "2 or 3".
    [[nodiscard]] std::string operandsNeeded(FuzzToolRow const& tool)
    {
        auto const rows = tool.operands.size();
        switch (tool.operandCount)
        {
            case OperandCount::Exactly: return std::format("exactly {}", rows);
            case OperandCount::AtLeast: return std::format("at least {}", rows);
            case OperandCount::TrailingOptional: {
                auto const required = requiredOperandsOf(tool);
                return required + 1 == rows ? std::format("{} or {}", required, rows)
                                            : std::format("{} to {}", required, rows);
            }
        }
        return {};
    }
    namespace corecli = ::core::cli;

    /// The width the usage texts are wrapped at.
    constexpr auto UsageWidth = 100U;

    /// The token that ends the options, by ::core::cli's convention.
    constexpr auto EndOfOptions = std::string_view { "--" };

    /// How long the campaign command line of a fuzz target's usage text runs, in seconds.
    constexpr auto CampaignSeconds = 3600;

    /// @p text wrapped at UsageWidth, at its spaces.
    [[nodiscard]] std::string wrapped(std::string_view text)
    {
        auto lines = std::string {};
        auto line = std::string {};
        for (auto const word: text | std::views::split(' '))
        {
            auto const spelled = std::string_view { word.begin(), word.end() };
            if (!line.empty() && line.size() + 1 + spelled.size() > UsageWidth)
            {
                lines += line + '\n';
                line.clear();
            }
            line += line.empty() ? std::string { spelled } : std::format(" {}", spelled);
        }
        return lines + line + '\n';
    }

    /// The first lines of @p tool's usage text: its name, and what it does.
    [[nodiscard]] std::string headline(FuzzToolRow const& tool)
    {
        return wrapped(std::format("{}: {}", tool.name, tool.summary));
    }

    /// The ::core::cli key of @p row's option in a parse of @p tool.
    [[nodiscard]] std::string optionKey(FuzzToolRow const& tool, FuzzToolOptionRow const& row)
    {
        return std::format("{}.{}", tool.name, row.name);
    }

    /// The ::core::cli description of @p tool's command line, from FuzzToolOptions and its operands.
    [[nodiscard]] corecli::Command commandOf(FuzzToolRow const& tool)
    {
        auto options = corecli::OptionList {};
        for (auto const& row: FuzzToolOptions)
            options.push_back(corecli::Option {
                .name = corecli::OptionName { row.shortName, row.name },
                .v = corecli::Value { false },
                .helpText = row.help,
            });
        auto placeholder = placeholdersOf(tool);
        auto help = std::string {};
        for (auto const& operand: tool.operands)
            help += std::format("{}: {} ", operand.placeholder, operand.help);
        help += "An operand named like an option (h, help) follows --.";
        return corecli::Command { .name = tool.name,
                                  .options = std::move(options),
                                  .verbatim = corecli::Verbatim { .placeholder = std::move(placeholder),
                                                                  .helpText = std::move(help) } };
    }

    /// The ::core::cli usage text of @p tool: its usage line, options and operands.
    [[nodiscard]] std::string coreUsage(FuzzToolRow const& tool)
    {
        auto style = corecli::HelpDisplayStyle {};
        style.colors.reset();
        style.hyperlink = false;
        style.optionStyle = corecli::OptionStyle::Posix;
        return headline(tool) + corecli::helpText(commandOf(tool), style, UsageWidth);
    }

    /// A refused command line of @p tool: @p why, and how to see its usage.
    [[nodiscard]] EarlyExit refusal(FuzzToolRow const& tool, std::string_view why)
    {
        return EarlyExit { .kind = EarlyExitKind::CommandLine,
                           .text =
                               std::format("{}: {}\n{}: -h shows the usage.\n", tool.name, why, tool.name) };
    }

    /// The help of @p tool, as an early exit.
    [[nodiscard]] EarlyExit help(FuzzToolRow const& tool, FuzzBuild build)
    {
        return EarlyExit { .kind = EarlyExitKind::Help, .text = toolHelp(tool.tool, build) };
    }

    /// The FuzzToolOptions row @p token spells (`-h`, `--help`), or nullptr when it spells none.
    [[nodiscard]] FuzzToolOptionRow const* optionSpelledBy(std::string_view token)
    {
        auto const spells = [token](FuzzToolOptionRow const& row) {
            return (token.size() == 2 && token[0] == '-' && token[1] == row.shortName)
                   || (token.starts_with(EndOfOptions) && token.substr(EndOfOptions.size()) == row.name);
        };
        auto const row = std::ranges::find_if(FuzzToolOptions, spells);
        return row == FuzzToolOptions.end() ? nullptr : &*row;
    }

    /// Whether @p token is spelled like an option: a dash and more. A lone `-` is an operand.
    [[nodiscard]] bool looksLikeOption(std::string_view token)
    {
        return token.size() > 1 && token.front() == '-';
    }

    /// What a FuzzToolOptions row given on the command line does.
    [[nodiscard]] EarlyExit optionGiven(FuzzToolRow const& tool,
                                        FuzzToolOptionRow const& row,
                                        FuzzBuild build)
    {
        switch (row.option)
        {
            case FuzzToolOption::Help: return help(tool, build);
        }
        return help(tool, build);
    }

    /// The directories section of a fuzz target's usage text.
    void appendInputs(std::string& text, FuzzToolRow const& tool)
    {
        text +=
            std::format("\nInputs:\n  Committed: tests/fuzz/regressions/{}, every input a regression or a "
                        "seed; start every run from it.\n",
                        tool.inputs);
        if (!tool.seeds.empty())
            text += std::format("  Generated seeds: `{}` writes them; start a campaign from them too.\n",
                                tool.seeds);
        if (!tool.environment.empty())
            text += std::format("\nEnvironment:\n  {}\n", tool.environment);
    }

    /// The corpus directories a fuzz target's runs start from: the run's own, then the committed inputs and
    /// the generated seeds.
    [[nodiscard]] std::string corpusOf(FuzzToolRow const& tool)
    {
        auto corpus = std::format("out/fuzz/{} tests/fuzz/regressions/{}", tool.inputs, tool.inputs);
        if (!tool.seeds.empty())
            corpus += std::format(" out/fuzz/seeds/{}", tool.inputs);
        return corpus;
    }

    /// A fuzz target's usage text under libFuzzer.
    [[nodiscard]] std::string libFuzzerHelp(FuzzToolRow const& tool)
    {
        auto text = headline(tool) + '\n';
        text += std::format("Usage: {} [FLAG...] CORPUS [DIRECTORY...]\n", tool.name);
        text += std::format("       {} [FLAG...] FILE...\n\n", tool.name);
        text +=
            "  The first form fuzzes: it starts from every input of CORPUS and the DIRECTORY list, and adds "
            "what finds new\n  coverage to CORPUS. The second runs each FILE once, and exits: how a finding "
            "is reproduced.\n";
        text += "\nOptions:\n";
        for (auto const& row: FuzzToolOptions)
            text += std::format("  -{}, --{}  {}\n", row.shortName, row.name, row.help);
        appendInputs(text, tool);
        text += "\nlibFuzzer flags (-help=1 lists every one):\n";
        auto const width =
            std::ranges::max(LibFuzzerFlags, {}, [](auto const& row) { return row.flag.size(); }).flag.size();
        for (auto const& row: LibFuzzerFlags)
            text += std::format("  {:<{}}  {}\n", row.flag, width, row.help);
        text += std::format("\nA smoke run of one minute:\n  mkdir -p out/fuzz/{}\n  {} -max_total_time=60 "
                            "-max_len={} -timeout={} -print_final_stats=1\n      {}\n",
                            tool.inputs,
                            tool.name,
                            tool.maxLength,
                            tool.libFuzzerTimeout.count(),
                            corpusOf(tool));
        text +=
            std::format("\nA campaign (docs/fuzzing.md has the budgets; never locally from 22:00 to 08:00):\n"
                        "  nice -n 19 {} -fork=8 -max_total_time={} -rss_limit_mb=2048 -timeout={} "
                        "-max_len={} -print_final_stats=1\n      -artifact_prefix=out/fuzz/{}-findings/ {}\n",
                        tool.name,
                        CampaignSeconds,
                        tool.libFuzzerTimeout.count(),
                        tool.maxLength,
                        tool.inputs,
                        corpusOf(tool));
        text +=
            "\nCtrl+C or SIGTERM stops it once the input that runs ends (within -timeout; libFuzzer's "
            "default is "
            "1200 s),\nwith exit status 72 and, given -print_final_stats=1, libFuzzer's final statistics; a "
            "second Ctrl+C\nstops it at once. The guide is docs/fuzzing.md.\n";
        return text;
    }

    /// A fuzz target's usage text outside libFuzzer, where its replay main runs it.
    [[nodiscard]] std::string replayHelp(FuzzToolRow const& tool)
    {
        auto text = coreUsage(tool);
        text +=
            "\nThis build replays inputs and does not fuzz: fuzzing, and libFuzzer's flags, need a build of "
            "the clang-fuzz or\nclang-fuzz-asan preset. Exits with 0 when every input passed, 1 at the "
            "first finding, 2 on a command line\nor file error.\n";
        appendInputs(text, tool);
        text += "\nThe guide is docs/fuzzing.md.\n";
        return text;
    }

} // namespace

std::string toolHelp(FuzzTool tool, FuzzBuild build)
{
    auto const& row = fuzzToolRow(tool);
    if (row.kind == FuzzToolKind::Writer)
        return coreUsage(row)
               + "\nExits with 0, or 2 on a command line or file error. The guide is docs/fuzzing.md.\n";
    switch (build)
    {
        case FuzzBuild::LibFuzzer: return libFuzzerHelp(row);
        case FuzzBuild::Replay: return replayHelp(row);
    }
    return replayHelp(row);
}

EarlyExit commandLineRefusal(FuzzTool tool, std::string_view why)
{
    return refusal(fuzzToolRow(tool), why);
}

std::expected<std::vector<std::string>, EarlyExit> parseToolCommandLine(
    FuzzTool tool, std::span<std::string_view const> tokens)
{
    auto const& row = fuzzToolRow(tool);
    auto arguments = corecli::StringViewList { row.name };
    arguments.insert(arguments.end(), tokens.begin(), tokens.end());
    auto const parsed = corecli::parse(commandOf(row), arguments);
    if (!parsed)
        return std::unexpected { refusal(row, parsed.error().message) };
    for (auto const& option: FuzzToolOptions)
        if (parsed->boolean(optionKey(row, option)))
            return std::unexpected { optionGiven(row, option, FuzzBuild::Replay) };
    // ::core::cli takes every token from the first operand on as an operand (contour-terminal/core-cpp#106),
    // so an option after an operand is told apart here: unless a `--` ended the options, a token spelled like
    // one is an option, never an input.
    auto const& operands = parsed->verbatim;
    auto const firstOperand = tokens.size() - operands.size();
    auto const ended = firstOperand > 0 && tokens[firstOperand - 1] == EndOfOptions;
    if (!ended)
        for (auto const operand: operands | std::views::drop(1))
        {
            if (auto const* option = optionSpelledBy(operand))
                return std::unexpected { optionGiven(row, *option, FuzzBuild::Replay) };
            if (looksLikeOption(operand))
                return std::unexpected { refusal(row, std::format("Unknown option \"{}\".", operand)) };
        }
    if (!operandsFit(row, operands.size()))
        return std::unexpected { refusal(
            row, std::format("{} operands given, {} needed.", operands.size(), operandsNeeded(row))) };
    auto result = std::vector<std::string> {};
    std::ranges::transform(
        operands, std::back_inserter(result), [](auto operand) { return std::string { operand }; });
    return result;
}

std::expected<void, EarlyExit> screenLibFuzzerCommandLine(FuzzTool tool,
                                                          std::span<std::string_view const> tokens)
{
    auto const& row = fuzzToolRow(tool);
    for (auto const token: tokens)
    {
        // OSS-Fuzz's runner puts a bare `--` before the flags it gives, which libFuzzer ignores.
        if (token == EndOfOptions)
            continue;
        if (auto const* option = optionSpelledBy(token))
            return std::unexpected { optionGiven(row, *option, FuzzBuild::LibFuzzer) };
        // libFuzzer ignores every `--` token, and warns about a one-dash token that names no flag of its own
        // and goes on: either way a mistyped option would start a run. Each of its flags is `-name=value`.
        if (token.starts_with(EndOfOptions))
            return std::unexpected { refusal(row,
                                             std::format("Unknown option \"{}\"; libFuzzer's flags take one "
                                                         "dash (-help=1 lists them).",
                                                         token)) };
        if (looksLikeOption(token) && !token.contains('='))
            return std::unexpected { refusal(row,
                                             std::format("Unknown option \"{}\"; each libFuzzer flag is "
                                                         "-name=value (-help=1 lists them).",
                                                         token)) };
    }
    return {};
}

int reportEarlyExit(EarlyExit const& exit)
{
    switch (exit.kind)
    {
        case EarlyExitKind::Help: std::print("{}", exit.text); return 0;
        case EarlyExitKind::CommandLine: std::print(stderr, "{}", exit.text); return ExitUsage;
    }
    return ExitUsage;
}

std::vector<std::string_view> argumentsOf(int argc, char const* const* argv)
{
    auto const all = std::span { argv, static_cast<std::size_t>(argc) };
    auto arguments = std::vector<std::string_view> {};
    for (auto const* argument: all | std::views::drop(1))
        arguments.emplace_back(argument);
    return arguments;
}

} // namespace isoline::fuzz
