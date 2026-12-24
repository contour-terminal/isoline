// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <vector>

#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/dwarf/detail/Abbreviations.hpp>

namespace isoline::dwarf::detail
{

/// What the units of one DebugInfo share, at one address for all its life. Its members are filled by
/// DebugInfo::of() and do not grow after that; the tables fill themselves.
struct Context
{
    Sections sections {};                            ///< The sections.
    Limits limits {};                                ///< What to refuse.
    ReadCounters counters {};                        ///< What was read.
    std::vector<AbbreviationTable> abbreviations {}; ///< The tables the units name, by where they begin.
    std::vector<Unit> units {};                      ///< The units, by where they begin.

    /// The unit that holds a place.
    /// @param offset The place in .debug_info.
    /// @return The unit, or nullptr for a place past the last one.
    [[nodiscard]] Unit const* unitAt(uint64_t offset) const noexcept;

    /// The entry at a place.
    /// @param offset The place in .debug_info.
    /// @return The entry, as Unit::entryAt() gives it; BadOffset outside of all units.
    [[nodiscard]] Expected<Entry> entryAt(uint64_t offset) const;
};

} // namespace isoline::dwarf::detail
