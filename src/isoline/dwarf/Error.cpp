// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/Error.hpp>

#include <format>
#include <string>
#include <utility>

#include <isoline/dwarf/Sections.hpp>

namespace isoline::dwarf
{

std::string describe(Error const& error)
{
    return std::format("{} ({}+{:#x})",
                       ErrorTable[std::to_underlying(error.code)].message,
                       SectionTable[std::to_underlying(error.section)].name,
                       error.offset);
}

} // namespace isoline::dwarf
