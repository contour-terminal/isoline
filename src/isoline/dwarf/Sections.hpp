// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace isoline::dwarf
{

/// The sections debug information lies in.
///
/// The enumerators are the rows of SectionTable, in the same order.
enum class SectionId : uint8_t
{
    Abbrev,
    Addr,
    Info,
    Line,
    LineStr,
    Loc,
    LocLists,
    Ranges,
    RngLists,
    Str,
    StrOffsets,
};

/// The last SectionId enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastSectionId = SectionId::StrOffsets;

/// How many sections there are.
inline constexpr auto SectionCount = static_cast<std::size_t>(std::to_underlying(LastSectionId)) + 1;

/// One row of SectionTable: a section and its name in a file.
struct SectionRow
{
    SectionId section;     ///< The section this row describes; equal to the row's index.
    std::string_view name; ///< Its name: that of the custom section in a Wasm module.
};

/// Every section, one row per SectionId enumerator, in enumerator order.
inline constexpr auto SectionTable = std::to_array<SectionRow>({
    { .section = SectionId::Abbrev, .name = ".debug_abbrev" },
    { .section = SectionId::Addr, .name = ".debug_addr" },
    { .section = SectionId::Info, .name = ".debug_info" },
    { .section = SectionId::Line, .name = ".debug_line" },
    { .section = SectionId::LineStr, .name = ".debug_line_str" },
    { .section = SectionId::Loc, .name = ".debug_loc" },
    { .section = SectionId::LocLists, .name = ".debug_loclists" },
    { .section = SectionId::Ranges, .name = ".debug_ranges" },
    { .section = SectionId::RngLists, .name = ".debug_rnglists" },
    { .section = SectionId::Str, .name = ".debug_str" },
    { .section = SectionId::StrOffsets, .name = ".debug_str_offsets" },
});

// As many rows as enumerators, whose sections only rise: each row is at its enumerator's index. Spelled here,
// not through isoline/meta/EnumRows.hpp: this library uses no other of Isoline's.
static_assert(SectionTable.size() == SectionCount
                  && std::ranges::adjacent_find(SectionTable,
                                                std::ranges::greater_equal {},
                                                &SectionRow::section)
                         == SectionTable.end(),
              "SectionTable must hold one row per SectionId, at the index of its enumerator");

/// The section called @p name.
///
/// A module may hold two custom sections of one name; a linker never writes that. The first one counts: a
/// caller that fills Sections leaves a section alone that it has set already.
/// @param name The name, such as ".debug_info".
/// @return The section; nothing for a name that is none of SectionTable's.
[[nodiscard]] std::optional<SectionId> sectionOf(std::string_view name) noexcept;

/// The debug sections, as the caller keeps them; an absent one is empty.
struct Sections
{
    std::array<std::span<std::byte const>, SectionCount> bytes {}; ///< The bytes, indexed by SectionId.

    /// The bytes of a section.
    /// @param section The section.
    /// @return Its bytes, to read or to set; empty for an absent one.
    [[nodiscard]] constexpr std::span<std::byte const>& operator[](SectionId section) noexcept
    {
        return bytes[std::to_underlying(section)];
    }

    /// @copydoc operator[]
    [[nodiscard]] constexpr std::span<std::byte const> const& operator[](SectionId section) const noexcept
    {
        return bytes[std::to_underlying(section)];
    }
};

/// How many bytes of each section were decoded so far: what laziness and cost are measured by. Bytes read
/// twice count twice, as do those of an attribute that is stepped over; a unit that is stepped over does not.
struct ReadCounters
{
    std::array<uint64_t, SectionCount> bytes {}; ///< The counts, indexed by SectionId.

    /// The count of a section.
    /// @param section The section.
    /// @return Its count, to read or to raise.
    [[nodiscard]] constexpr uint64_t& operator[](SectionId section) noexcept
    {
        return bytes[std::to_underlying(section)];
    }

    /// @copydoc operator[]
    [[nodiscard]] constexpr uint64_t const& operator[](SectionId section) const noexcept
    {
        return bytes[std::to_underlying(section)];
    }
};

} // namespace isoline::dwarf
