// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/SymbolSource.hpp>

#include <string>
#include <string_view>
#include <utility>

#include <isoline/dwarf/Error.hpp>

namespace isoline::symbols
{

std::string describe(SymbolError const& error)
{
    auto text = std::string { SymbolErrorTable[std::to_underlying(error.code)].message };
    auto separator = std::string_view { ": " };
    for (auto const& file: error.files)
    {
        text.append(separator).append(file);
        separator = ", ";
    }
    if (error.cause.has_value())
        text.append(": ").append(dwarf::describe(*error.cause));
    return text;
}

} // namespace isoline::symbols
