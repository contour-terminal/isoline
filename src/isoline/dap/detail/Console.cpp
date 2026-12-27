// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/Console.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <string>
#include <string_view>

#include <isoline/dap/detail/ShownName.hpp>
#include <isoline/meta/EnumRows.hpp>

namespace isoline::dap::detail
{

namespace
{
    constexpr auto Blanks = std::string_view { " \t\r\n" };

    /// Whether a command is about an expression.
    enum class Takes : uint8_t
    {
        Nothing,
        Expression,
    };

    /// A command of the console.
    struct ConsoleRow
    {
        ConsoleVerb verb;      ///< What it asks for; equal to the row's index.
        std::string_view word; ///< How it begins; empty for a plain expression.
        Takes takes;           ///< What follows.
        std::string_view does; ///< What it is good for, for `:help`.
    };

    constexpr auto ConsoleCommands = std::to_array<ConsoleRow>({
        { .verb = ConsoleVerb::Show, .word = "", .takes = Takes::Expression, .does = "shows what it is" },
        { .verb = ConsoleVerb::Explain,
          .word = ":explain",
          .takes = Takes::Expression,
          .does = "tells which rule shows a value, and why another does not" },
        { .verb = ConsoleVerb::Raw,
          .word = ":raw",
          .takes = Takes::Expression,
          .does = "shows a value as its language has it, without a rule" },
        { .verb = ConsoleVerb::Help, .word = ":help", .takes = Takes::Nothing, .does = "shows this" },
    });

    static_assert(meta::rowsAtEnumeratorIndex<LastConsoleVerb>(ConsoleCommands, &ConsoleRow::verb),
                  "ConsoleCommands must hold one row per ConsoleVerb, at the index of its enumerator");

    /// How much of a word that is no command is said back.
    constexpr auto MostOfWord = std::size_t { 32 };
} // namespace

std::expected<ConsoleLine, std::string> readConsoleLine(std::string_view text)
{
    auto const begin = text.find_first_not_of(Blanks);
    if (begin == std::string_view::npos || text[begin] != ':')
        return ConsoleLine { .expression = text };
    auto const line = text.substr(begin);
    auto const word = line.substr(0, line.find_first_of(Blanks));
    auto const row = std::ranges::find(ConsoleCommands, word, &ConsoleRow::word);
    if (row == ConsoleCommands.end())
        return std::unexpected { std::format("there is no command `{}`; `:help` shows those there are",
                                             shownName(word, MostOfWord)) };
    auto const start = line.find_first_not_of(Blanks, word.size());
    auto const isEmpty = start == std::string_view::npos;
    if (row->takes == Takes::Expression && isEmpty)
        return std::unexpected { std::format("`{}` needs an expression behind it", row->word) };
    if (row->takes == Takes::Nothing && !isEmpty)
        return std::unexpected { std::format("nothing goes behind `{}`", row->word) };
    return ConsoleLine { .verb = row->verb,
                         .expression = isEmpty ? std::string_view {} : line.substr(start) };
}

std::string consoleHelp()
{
    auto text = std::string {};
    for (auto const& row: ConsoleCommands)
        text += std::format("{}{}{}{}: {}",
                            text.empty() ? "" : "\n",
                            row.word,
                            row.word.empty() || row.takes == Takes::Nothing ? "" : " ",
                            row.takes == Takes::Expression ? "EXPRESSION" : "",
                            row.does);
    return text;
}

} // namespace isoline::dap::detail
