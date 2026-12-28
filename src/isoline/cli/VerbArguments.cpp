// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/VerbArguments.hpp>

#include <core/cli/CLI.hpp>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace isoline::cli
{

namespace
{
    namespace corecli = ::core::cli;

    /// The two defaults a part is parsed with: an option whose value differs between the two parses
    /// was not given.
    constexpr auto FirstDefault = std::string_view {};
    constexpr auto SecondDefault = std::string_view { "\x01" };

    /// The token that ends the options, by ::core::cli's convention.
    constexpr auto EndOfOptions = std::string_view { "--" };

    /// One part of a verb's command line, parsed twice.
    struct ParsedPart
    {
        corecli::FlagStore first;  ///< Parsed with FirstDefault.
        corecli::FlagStore second; ///< Parsed with SecondDefault.
    };

    /// Parses @p tokens as the command @p syntax names, with an operand or without, once with each
    /// default.
    /// @param syntax The verb.
    /// @param tokens The tokens after its name.
    /// @param operand The operand the command takes, or nothing for options alone.
    /// @return Both parses, or ::core::cli's sentence for what is wrong.
    std::expected<ParsedPart, std::string> parsePart(VerbSyntax const& syntax,
                                                     std::span<std::string_view const> tokens,
                                                     std::optional<corecli::Verbatim> const& operand)
    {
        auto arguments = corecli::StringViewList { syntax.verb };
        arguments.insert(arguments.end(), tokens.begin(), tokens.end());
        auto const parseWith = [&](std::string_view defaultValue) {
            return corecli::parse(corecli::Command { .name = syntax.verb,
                                                     .options = verbOptionList(syntax.options, defaultValue),
                                                     .verbatim = operand },
                                  arguments);
        };
        auto first = parseWith(FirstDefault);
        if (!first)
            return std::unexpected { std::move(first).error().message };
        // The second parse reads the same tokens by the same rules as the first, so it cannot fail where
        // the first did not; if it did, value() throws, and the tool reports an internal error.
        auto second = parseWith(SecondDefault).value();
        return ParsedPart { .first = std::move(*first), .second = std::move(second) };
    }

    /// Takes the options a part gives into @p arguments, over what they held.
    /// @param syntax The verb.
    /// @param part The part.
    /// @param arguments The arguments so far.
    void takeOptions(VerbSyntax const& syntax, ParsedPart const& part, VerbArguments& arguments)
    {
        for (auto const option: syntax.options)
        {
            auto const& row = rowOf(option);
            // A repeated option never reaches ::core::cli: takeRepeated() took it out first.
            if (row.kind == OptionKind::Repeated)
                continue;
            auto const key = std::format("{}.{}", syntax.verb, row.name);
            auto& slot = arguments.options[static_cast<std::size_t>(option)];
            if (row.kind == OptionKind::Flag)
            {
                // A flag is given where it parses true; both parses agree, as a flag has no default.
                if (part.first.get<bool>(key))
                    slot = std::string {};
                continue;
            }
            if (auto const& value = part.first.str(key); value == part.second.str(key))
                slot = value;
        }
    }

    /// @return Whether @p token is spelled like an option: `-x`, `-name`, `--name` or `--name=value`, as
    ///         ::core::cli reads one. `-` (standard input) is not; `--` is, and the caller takes it first.
    bool looksLikeOption(std::string_view token)
    {
        return token.size() > 1 && token.front() == '-';
    }

    /// @return Whether the option token @p token names a value option of @p syntax without its value,
    ///         which is then the next token, as ::core::cli reads it.
    bool takesNextToken(VerbSyntax const& syntax, std::string_view token)
    {
        auto const isLong = token.starts_with(EndOfOptions);
        auto const name = token.substr(isLong ? 2 : 1);
        if (isLong && name.contains('='))
            return false;
        auto const option = std::ranges::find_if(syntax.options, [name](VerbOption candidate) {
            auto const& row = rowOf(candidate);
            return name == row.name || (name.size() == 1 && name.front() == row.shortName);
        });
        return option != syntax.options.end() && rowOf(*option).kind != OptionKind::Flag;
    }

    /// The Repeated option of @p syntax that the option token @p token names, and its value where the token
    /// carries it (`--dir=a`).
    struct RepeatedToken
    {
        VerbOption option;                     ///< The option.
        std::optional<std::string_view> value; ///< Its value, where the token holds it.
    };

    /// @param syntax The verb. @param token A token that is not EndOfOptions itself.
    /// @return The Repeated option @p token names, long-spelled; none for any other token.
    std::optional<RepeatedToken> repeatedOptionOf(VerbSyntax const& syntax, std::string_view token)
    {
        if (!token.starts_with(EndOfOptions))
            return std::nullopt;
        auto const spelled = token.substr(EndOfOptions.size());
        auto const equals = spelled.find('=');
        auto const name = spelled.substr(0, equals);
        auto const option = std::ranges::find_if(syntax.options, [name](VerbOption candidate) {
            return rowOf(candidate).kind == OptionKind::Repeated && rowOf(candidate).name == name;
        });
        if (option == syntax.options.end())
            return std::nullopt;
        if (equals == std::string_view::npos)
            return RepeatedToken { .option = *option, .value = std::nullopt };
        return RepeatedToken { .option = *option, .value = spelled.substr(equals + 1) };
    }

    /// Takes every Repeated option out of @p tokens into @p arguments, in order, where an option may stand:
    /// before the input, and after it until the options end (parseVerbArguments()). ::core::cli keeps one
    /// value per option, so these never reach it.
    /// @param syntax The verb.
    /// @param tokens The tokens after its name.
    /// @param arguments Where the values go.
    /// @return The other tokens, in order.
    std::vector<std::string_view> takeRepeated(VerbSyntax const& syntax,
                                               std::span<std::string_view const> tokens,
                                               VerbArguments& arguments)
    {
        auto kept = std::vector<std::string_view> {};
        auto seenInput = false;
        auto at = std::size_t { 0 };
        while (at < tokens.size())
        {
            auto const token = tokens[at];
            if (token == EndOfOptions)
                break;
            if (!looksLikeOption(token))
            {
                // The input; after it, the first other bare word starts the trailing arguments.
                if (seenInput)
                    break;
                seenInput = true;
                kept.push_back(token);
                ++at;
                continue;
            }
            if (auto const repeated = repeatedOptionOf(syntax, token);
                repeated && (repeated->value || at + 1 < tokens.size()))
            {
                auto& values = arguments.repeated[static_cast<std::size_t>(repeated->option)];
                values.emplace_back(repeated->value ? *repeated->value : tokens[at + 1]);
                at += repeated->value ? 1 : 2;
                continue;
            }
            kept.push_back(token);
            ++at;
            if (takesNextToken(syntax, token) && at < tokens.size())
                kept.push_back(tokens[at++]);
        }
        auto const rest = tokens.subspan(at);
        kept.insert(kept.end(), rest.begin(), rest.end());
        return kept;
    }

    /// Takes the input, the options after it and the trailing arguments into @p arguments.
    /// @param syntax The verb, which takes an input.
    /// @param tokens The tokens after its name, without the repeated options.
    /// @param operands Those of them ::core::cli read as operands: the last ones.
    /// @param arguments The arguments so far.
    /// @return Nothing, or a sentence saying what is wrong.
    std::expected<void, std::string> takeOperands(VerbSyntax const& syntax,
                                                  std::span<std::string_view const> tokens,
                                                  std::span<std::string_view const> operands,
                                                  VerbArguments& arguments)
    {
        if (operands.empty())
            return std::unexpected { std::string { "no input given" } };
        // The operands are the last tokens. A `--` before them ended the options, unless it was an option's
        // value: then the tokens before it do not parse as options alone.
        auto const firstOperand = tokens.size() - operands.size();
        auto const ended = firstOperand > 0 && tokens[firstOperand - 1] == EndOfOptions
                           && parsePart(syntax, tokens.first(firstOperand - 1), std::nullopt).has_value();
        auto const rest = operands.subspan(1);
        arguments.input = std::string { operands.front() };
        if (ended)
            arguments.trailing.assign(rest.begin(), rest.end());
        else
        {
            auto const tail = detail::splitVerbTail(syntax, rest);
            auto const options = parsePart(syntax, tail.options, std::nullopt);
            if (!options)
                return std::unexpected { options.error() };
            takeOptions(syntax, *options, arguments);
            arguments.trailing.assign(tail.trailing.begin(), tail.trailing.end());
        }
        if (!arguments.trailing.empty() && syntax.trailing != TrailingArguments::Allowed)
            return std::unexpected { std::format("Unexpected argument \"{}\" after the input.",
                                                 arguments.trailing.front()) };
        return {};
    }

    /// Refuses a value outside its option's choices.
    /// @param syntax The verb.
    /// @param arguments Its arguments.
    /// @return Nothing, or a sentence naming the value and the choices.
    std::expected<void, std::string> checkChoices(VerbSyntax const& syntax, VerbArguments const& arguments)
    {
        for (auto const option: syntax.options)
        {
            auto const& row = rowOf(option);
            auto const& value = arguments.option(option);
            if (!value || row.choices.empty() || std::ranges::find(row.choices, *value) != row.choices.end())
                continue;
            auto names = std::string {};
            for (auto const choice: row.choices)
                names += names.empty() ? std::string { choice } : std::format(", {}", choice);
            return std::unexpected { std::format("unknown {} '{}' ({})", row.choiceName, *value, names) };
        }
        return {};
    }

    /// Refuses a number below its option's least (VerbOptionRow::minimum), where the value is one: the verb
    /// that reads the number refuses any other text, so every verb that takes the option refuses a
    /// number the row does not accept the same way, before it runs.
    /// @param syntax The verb.
    /// @param arguments Its arguments.
    /// @return Nothing, or a sentence naming the option and its least.
    std::expected<void, std::string> checkMinimums(VerbSyntax const& syntax, VerbArguments const& arguments)
    {
        for (auto const option: syntax.options)
        {
            auto const& row = rowOf(option);
            auto const& text = arguments.option(option);
            if (!text || row.minimum == 0)
                continue;
            auto number = std::uint64_t { 0 };
            auto const* const end = text->data() + text->size();
            auto const [stop, error] = std::from_chars(text->data(), end, number);
            if (error == std::errc {} && stop == end && number < row.minimum)
                return std::unexpected { std::format(
                    "'{}' is below the least value of --{}, {}", *text, row.name, row.minimum) };
        }
        return {};
    }
} // namespace

namespace detail
{
    VerbTail splitVerbTail(VerbSyntax const& syntax, std::span<std::string_view const> rest)
    {
        auto tail = VerbTail {};
        auto at = std::size_t { 0 };
        while (at < rest.size())
        {
            auto const token = rest[at];
            if (token == EndOfOptions)
            {
                ++at;
                break;
            }
            if (!looksLikeOption(token))
                break;
            tail.options.push_back(token);
            ++at;
            if (takesNextToken(syntax, token) && at < rest.size())
                tail.options.push_back(rest[at++]);
        }
        auto const trailing = rest.subspan(at);
        tail.trailing.assign(trailing.begin(), trailing.end());
        return tail;
    }
} // namespace detail

corecli::OptionList verbOptionList(std::span<VerbOption const> options, std::string_view defaultValue)
{
    auto list = corecli::OptionList {};
    for (auto const option: options)
    {
        auto const& row = rowOf(option);
        auto value = row.kind == OptionKind::Flag ? corecli::Value { false }
                                                  : corecli::Value { std::string { defaultValue } };
        list.push_back(corecli::Option {
            .name = row.shortName == '\0' ? corecli::OptionName { row.name }
                                          : corecli::OptionName { row.shortName, row.name },
            .v = std::move(value),
            .helpText = row.help,
            .placeholder = row.placeholder,
        });
    }
    return list;
}

corecli::Verbatim verbOperand(VerbSyntax const& syntax)
{
    auto names = std::string {};
    for (auto const option: syntax.options)
    {
        auto const& row = rowOf(option);
        if (row.shortName != '\0')
            names += std::format("{}, ", row.shortName);
        names += std::format("{}, ", row.name);
    }
    if (!names.empty())
        names.resize(names.size() - 2);
    auto const trailing = syntax.trailing == TrailingArguments::Allowed
                              ? std::string_view { " The arguments after it are passed on: there, only "
                                                   "a token starting with - is an option, and options "
                                                   "end at the first other token, or at --." }
                              : std::string_view {};
    return corecli::Verbatim {
        .placeholder = "INPUT",
        .helpText =
            std::format("The input; - is standard input. An input named like an option ({}) follows --.{}",
                        names,
                        trailing),
    };
}

std::optional<corecli::Verbatim> verbOperands(VerbSyntax const& syntax)
{
    if (syntax.operand == OperandRule::None)
        return std::nullopt;
    return verbOperand(syntax);
}

std::expected<VerbArguments, std::string> parseVerbArguments(VerbSyntax const& syntax,
                                                             std::span<std::string_view const> given)
{
    auto arguments = VerbArguments {};
    auto const remaining = takeRepeated(syntax, given, arguments);
    auto const tokens = std::span<std::string_view const> { remaining };
    auto const head = parsePart(syntax, tokens, verbOperands(syntax));
    if (!head)
        return std::unexpected { head.error() };
    takeOptions(syntax, *head, arguments);
    if (syntax.operand == OperandRule::Required)
        if (auto const taken = takeOperands(syntax, tokens, head->first.verbatim, arguments); !taken)
            return std::unexpected { taken.error() };
    if (auto const checked = checkChoices(syntax, arguments); !checked)
        return std::unexpected { checked.error() };
    if (auto const checked = checkMinimums(syntax, arguments); !checked)
        return std::unexpected { checked.error() };
    return arguments;
}

} // namespace isoline::cli
