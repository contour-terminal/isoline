// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/Sections.hpp>

#include <algorithm>
#include <optional>
#include <string_view>

namespace isoline::dwarf
{

std::optional<SectionId> sectionOf(std::string_view name) noexcept
{
    auto const row = std::ranges::find(SectionTable, name, &SectionRow::name);
    if (row == SectionTable.end())
        return std::nullopt;
    return row->section;
}

} // namespace isoline::dwarf
