// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

namespace isoline::dap::detail
{

/// What a person asks for in the debug console. The enumerators are the rows of ConsoleCommands
/// (Console.cpp).
enum class ConsoleVerb : uint8_t
{
    Show,    ///< What an expression is: any text that does not begin with `:`.
    Explain, ///< `:explain EXPR`: why a value is shown the way it is.
    Raw,     ///< `:raw EXPR`: a value without the formatter that shows it.
    Help,    ///< `:help`: what there is.
};

/// The last ConsoleVerb enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastConsoleVerb = ConsoleVerb::Help;

/// A line of the debug console, taken apart.
struct ConsoleLine
{
    ConsoleVerb verb = ConsoleVerb::Show; ///< What is asked for.
    std::string_view expression {};       ///< About what: a part of the line, empty for Help.
};

/// Reads what a person entered in the debug console.
/// @param text The line, which must outlive the result.
/// @return It taken apart; or what is wrong with it, for the person.
[[nodiscard]] std::expected<ConsoleLine, std::string> readConsoleLine(std::string_view text);

/// The answer to `:help`.
/// @return A line for each command.
[[nodiscard]] std::string consoleHelp();

} // namespace isoline::dap::detail
