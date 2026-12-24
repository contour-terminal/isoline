// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/testing/SourceText.hpp>

#include <algorithm>
#include <ranges>
#include <string>
#include <string_view>

#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::symbols::testing
{

std::string simpleName(std::string_view function)
{
    auto name = std::string {};
    auto depth = 0;
    for (auto const letter: function)
    {
        depth -= letter == '>' ? 1 : 0;
        if (depth == 0 && letter != '<' && letter != '>')
            name += letter;
        depth += letter == '<' ? 1 : 0;
    }
    auto const separator = name.rfind("::");
    return separator == std::string::npos ? name : name.substr(separator + 2);
}

std::string lineOf(LogicalFrame const& frame)
{
    if (!frame.position.has_value())
        return "?";
    constexpr auto Guests = std::string_view { "/guest/" };
    auto const& path = frame.position->path;
    if (!path.starts_with(Guests))
        return path.substr(path.rfind('/') + 1);
    auto const source = dwarf::testing::readGuestFile(std::string_view { path }.substr(Guests.size()));
    auto line = std::string {};
    for (auto const each:
         source | std::views::split('\n') | std::views::drop(frame.position->line - 1) | std::views::take(1))
        line = std::string { std::string_view { each } };
    auto const text = std::string_view { line }.substr(std::min(line.find_first_not_of(' '), line.size()));
    auto const code = text.substr(0, text.find("//"));
    return std::string { code.substr(0, code.find_last_not_of(' ') + 1) };
}

} // namespace isoline::symbols::testing
