// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Error.hpp>

namespace isoline::dwarf
{

namespace detail
{
    struct Abbreviation;
} // namespace detail

class AttributeCursor;
class Unit;

/// Whether an entry may have children.
enum class HasChildren : uint8_t
{
    No,
    Yes,
};

namespace detail
{
    /// Whether the size of an entry's values is known without looking at them.
    enum class ValueSizes : uint8_t
    {
        Fixed,
        Varying,
    };
} // namespace detail

/// One entry of a unit: a place in .debug_info, decoded as it is asked.
///
/// An entry holds a pointer to its unit and a few offsets into the sections, 32 bytes in all, and owns
/// nothing: copy it and keep as many as needed, as long as the DebugInfo it comes from lives (see there).
/// Nothing found through an entry is remembered: asking twice reads twice, which is why an index should keep
/// what it needs.
class Entry
{
  public:
    /// The place of the entry, which names it: Unit::entryAt() and DebugInfo::entryAt() find it again.
    /// @return Its offset in .debug_info.
    [[nodiscard]] uint64_t offset() const noexcept { return _offset; }

    /// What the entry describes.
    /// @return Its tag, which may be none of Tag's names.
    [[nodiscard]] Tag tag() const noexcept { return _tag; }

    /// How deep the entry was found: 1 for a unit's root and for an entry found by its offset or by a
    /// reference, one more for each firstChild() from there.
    /// @return The depth, at most Limits::entryDepth.
    [[nodiscard]] uint16_t depth() const noexcept { return _depth; }

    /// The unit the entry lies in.
    /// @return The unit, which lives as long as the DebugInfo.
    [[nodiscard]] Unit const& unit() const noexcept { return *_unit; }

    /// Finds an attribute by name.
    /// @param name The attribute.
    /// @return The first one of that name, nothing if the entry has none, or why the entry cannot be read so
    ///         far: BadForm where a form of unknown size comes first.
    [[nodiscard]] Expected<std::optional<Attribute>> attribute(At name) const;

    /// All attributes, in their order. Cheaper than several calls of attribute().
    /// @return A cursor before the first one.
    [[nodiscard]] AttributeCursor attributes() const noexcept;

    /// The first entry below this one.
    /// @return The child, nothing if there is none, or why it cannot be read; TooDeep beyond
    ///         Limits::entryDepth.
    [[nodiscard]] Expected<std::optional<Entry>> firstChild() const;

    /// The next entry with the same parent. It reads every entry below this one to get there; an attribute
    /// DW_AT_sibling is not trusted. To visit all entries of a unit, use next().
    /// @return The sibling, nothing after the last one and for a unit's root, or why it cannot be read.
    [[nodiscard]] Expected<std::optional<Entry>> nextSibling() const;

    /// The entry written next, whatever its depth(): the first child, else the next sibling, else that of the
    /// nearest parent that has one. A walk by next() reads each entry once, and ends where the entry of depth
    /// 1 it came from ends: from a unit's root it visits the whole unit.
    /// @return The entry, nothing at the end, or why it cannot be read; TooDeep beyond Limits::entryDepth.
    [[nodiscard]] Expected<std::optional<Entry>> next() const;

    /// next() for a caller that reads the attributes too, which spares reading past them a second time.
    /// @param attributes A cursor of this entry's attributes(), wherever it stands: best at its end. One of
    ///                   another entry is not used.
    /// @return As next().
    [[nodiscard]] Expected<std::optional<Entry>> next(AttributeCursor const& attributes) const;

  private:
    friend class Unit;

    Entry(Unit const& unit,
          uint32_t offset,
          uint32_t values,
          uint16_t depth,
          detail::Abbreviation const& abbreviation) noexcept;

    /// The place behind the entry's attributes, where its first child or next sibling begins.
    [[nodiscard]] Expected<uint32_t> end() const;

    /// next(), from the place behind the entry's attributes.
    [[nodiscard]] Expected<std::optional<Entry>> nextFrom(uint32_t position) const;

    Unit const* _unit;
    uint32_t _offset;         ///< Where the entry begins, in .debug_info.
    uint32_t _values;         ///< Where its attributes' values begin, in .debug_info.
    uint32_t _specifications; ///< Where its attributes' names and forms begin, in .debug_abbrev.
    uint16_t _fixedBytes;     ///< The size of the values, less the addresses among them.
    uint16_t _addresses;      ///< How many addresses are among them.
    Tag _tag;
    uint16_t _depth;
    HasChildren _hasChildren;
    detail::ValueSizes _sizes;
};

/// Reads the attributes of an entry one by one. It lives as long as the entry could.
class AttributeCursor
{
  public:
    /// The next attribute.
    /// @return The attribute, nothing after the last one, or why it cannot be read; the cursor then stays
    /// where
    ///         it is.
    [[nodiscard]] Expected<std::optional<Attribute>> next();

    /// Where the values not yet read begin: after the last attribute, the end of the entry.
    /// @return The offset in .debug_info.
    [[nodiscard]] uint64_t offset() const noexcept { return _values.offset(); }

  private:
    friend class Entry;

    AttributeCursor(Unit const& unit,
                    uint32_t entry,
                    ByteReader const& specifications,
                    ByteReader const& values) noexcept:
        _unit { &unit }, _entry { entry }, _specifications { specifications }, _values { values }
    {
    }

    /// Reads what is left.
    /// @return The place behind the last value.
    [[nodiscard]] Expected<uint32_t> finish();

    Unit const* _unit;
    uint32_t _entry;            ///< Where the entry begins, in .debug_info.
    ByteReader _specifications; ///< The names and forms, in .debug_abbrev.
    ByteReader _values;         ///< The values, in .debug_info up to the end of the unit.
};

} // namespace isoline::dwarf
