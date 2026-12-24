// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Sections.hpp>

namespace isoline::dwarf
{

namespace detail
{
    struct Context;
    struct IndexTable;

    /// What the header of a unit says.
    struct UnitHeader
    {
        uint32_t offset = 0;               ///< Where the unit begins, in .debug_info.
        uint32_t end = 0;                  ///< Where it ends.
        uint32_t entries = 0;              ///< Where its entries begin.
        uint32_t abbreviations = 0;        ///< Where its abbreviations begin, in .debug_abbrev.
        uint16_t version = 0;              ///< The version of DWARF.
        uint8_t addressSize = 0;           ///< The bytes of an address.
        UnitType type = UnitType::Compile; ///< What the unit is.
        std::optional<Error> problem {};   ///< Why the entries cannot be read.
    };
} // namespace detail

/// One unit of .debug_info: what a compiler wrote for one source file.
///
/// A unit is part of its DebugInfo and cannot be copied; entries and attributes point to it. A unit the
/// reader does not support is there all the same, with a problem(), so that the others can be read.
class Unit
{
  public:
    /// How many offset tables a unit may have its part of: strings, addresses, range lists, location lists.
    static constexpr auto IndexTableCount = std::size_t { 4 };

    Unit(Unit const&) = delete;
    Unit& operator=(Unit const&) = delete;
    Unit(Unit&&) noexcept = default;
    Unit& operator=(Unit&&) noexcept = default;
    ~Unit() = default;

    /// The version of DWARF the unit is written in.
    /// @return 4 or 5; anything for a unit with a problem().
    [[nodiscard]] uint16_t version() const noexcept { return _header.version; }

    /// The size of an address.
    /// @return 4 or 8 bytes; anything for a unit with a problem().
    [[nodiscard]] uint8_t addressSize() const noexcept { return _header.addressSize; }

    /// What the unit is.
    /// @return UnitType::Compile or UnitType::Partial; anything for a unit with a problem().
    [[nodiscard]] UnitType type() const noexcept { return _header.type; }

    /// The place of the unit, from which the operands of DW_OP_convert and its like count.
    /// @return The offset of its header in .debug_info.
    [[nodiscard]] uint64_t offset() const noexcept { return _header.offset; }

    /// The end of the unit.
    /// @return The offset behind its last byte in .debug_info.
    [[nodiscard]] uint64_t endOffset() const noexcept { return _header.end; }

    /// Why the unit's entries cannot be read, as its header tells: UnsupportedVersion, UnsupportedUnit (split
    /// and type units, the 64-bit format, addresses of another size than 4 and 8), Truncated for a header
    /// that does not fit its unit, or BadOffset for abbreviations outside their section.
    /// @return The failure that root(), entryAt() and the look-ups by number give; nothing if there is none.
    [[nodiscard]] std::optional<Error> const& problem() const noexcept { return _header.problem; }

    /// The unit's own entry, above all others.
    /// @return The entry, at depth 1, or why it cannot be read.
    [[nodiscard]] Expected<Entry> root() const;

    /// The entry at a place, such as Entry::offset() gave. A place that is not the start of an entry may give
    /// a meaningless one.
    /// @param offset The place in .debug_info, not in the unit.
    /// @return The entry, at depth 1; BadOffset for a place outside the unit's entries or at the end of a
    /// list
    ///         of children.
    [[nodiscard]] Expected<Entry> entryAt(uint64_t offset) const;

    /// The address the unit's lists count from, before they choose another base: DW_AT_low_pc of the root.
    /// The root is read once, for this and for the unit's parts of the offset tables.
    /// @return The address, which may be dead; 0 if the root has none; or why it cannot be read.
    [[nodiscard]] Expected<uint64_t> baseAddress() const;

    /// The unit's address number @p index (.debug_addr), as the forms addrx, DW_OP_addrx and the lists of
    /// version 5 name it.
    /// @param index The number.
    /// @return The address; BadOffset if the unit has no such one, NoSection without the section.
    [[nodiscard]] Expected<uint64_t> addressAt(uint64_t index) const;

    /// The unit's string number @p index (.debug_str_offsets).
    /// @param index The number.
    /// @param longest The most bytes it may have, as for text().
    /// @return A view of it; BadOffset, NoSection, or as text().
    [[nodiscard]] Expected<std::string_view> stringAt(
        uint64_t index, uint64_t longest = std::numeric_limits<uint64_t>::max()) const;

    /// The unit's range list number @p index.
    /// @param index The number.
    /// @return Its place in .debug_rnglists; BadOffset or NoSection.
    [[nodiscard]] Expected<uint64_t> rangeListAt(uint64_t index) const;

    /// The unit's location list number @p index.
    /// @param index The number.
    /// @return Its place in .debug_loclists; BadOffset or NoSection.
    [[nodiscard]] Expected<uint64_t> locationListAt(uint64_t index) const;

    /// The string at a place of a section.
    /// @param section The section, such as SectionId::Str.
    /// @param offset The place.
    /// @param longest The most bytes it may have; no more are looked at.
    /// @return A view of it, without its end; BadOffset, NoSection, Truncated for one without an end, or
    ///         LimitReached for one beyond @p longest or Limits::stringLength.
    [[nodiscard]] Expected<std::string_view> text(
        SectionId section, uint64_t offset, uint64_t longest = std::numeric_limits<uint64_t>::max()) const;

    /// A reader of a section, whose bytes count in DebugInfo::counters().
    /// @param section The section.
    /// @param offset Where to begin.
    /// @return The reader, up to the section's end; NoSection for one that is absent, BadOffset for a place
    ///         past its end.
    [[nodiscard]] Expected<ByteReader> reader(SectionId section, uint64_t offset) const;

    /// What the reader refuses to go beyond.
    /// @return The limits given to DebugInfo::of().
    [[nodiscard]] Limits const& limits() const noexcept;

  private:
    friend class Attribute;
    friend class DebugInfo;
    friend class Entry;

    /// A unit as DebugInfo::of() makes it.
    /// @param context What all units share; it must outlive the unit.
    /// @param header What the unit's header says.
    /// @param abbreviationTable Which table of the context holds its abbreviations.
    Unit(detail::Context& context, detail::UnitHeader const& header, uint32_t abbreviationTable) noexcept:
        _context { &context }, _header { header }, _abbreviationTable { abbreviationTable }
    {
    }

    /// What lies at a place among the entries.
    struct Step
    {
        std::optional<Entry> entry; ///< The entry; nothing at the end of a list of children.
        uint32_t next = 0;          ///< Behind that end.
    };

    /// Reads what begins at @p offset, before the unit's end.
    [[nodiscard]] Expected<Step> stepAt(uint32_t offset, uint32_t depth) const;

    /// The entry at @p offset of .debug_info, whichever unit it lies in.
    [[nodiscard]] Expected<Entry> entryInAnyUnit(uint64_t offset) const;

    /// Where the entries begin, in .debug_info.
    [[nodiscard]] uint32_t entriesOffset() const noexcept { return _header.entries; }

    /// Where the unit's abbreviations end at the latest, in .debug_abbrev.
    [[nodiscard]] uint32_t abbreviationsEnd() const noexcept;

    /// A reader of a part of a section that is there.
    [[nodiscard]] ByteReader readerWithin(SectionId section, uint64_t begin, uint64_t end) const noexcept;

    /// Number @p index of the unit's part of @p table.
    [[nodiscard]] Expected<uint64_t> indexed(detail::IndexTable const& table, uint64_t index) const;

    /// Reads from the root where the unit's parts of the offset tables begin, and _baseAddress.
    void readBases() const;

    /// Whether the root was asked for _bases.
    enum class Bases : uint8_t
    {
        Unread,
        Read,
    };

    detail::Context* _context;
    detail::UnitHeader _header;
    uint32_t _abbreviationTable;
    // Read when first needed: opening reads no entry, and the root may use an index before it gives its base.
    mutable std::array<uint32_t, IndexTableCount> _bases {}; ///< 0: the root gives none.
    mutable Bases _basesRead = Bases::Unread;
    mutable Expected<uint64_t> _baseAddress { 0 };
};

} // namespace isoline::dwarf
