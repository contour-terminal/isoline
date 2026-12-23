// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/dwarf/Unit.hpp>

namespace isoline::dwarf::detail
{

/// Which list is read.
enum class ListKind : uint8_t
{
    Ranges,
    Locations,
};

/// What an entry of a list gives.
enum class ListEntryKind : uint8_t
{
    Nothing, ///< No address: it sets the base, or its range is empty, dead or beyond the address space.
    Range,   ///< A range.
    Default, ///< What holds where no range does.
};

/// An entry of a list.
struct ListEntry
{
    ListEntryKind kind = ListEntryKind::Nothing; ///< What it gives.
    AddressRange range {};                       ///< The range, for ListEntryKind::Range.
    std::span<std::byte const> expression {};    ///< The expression, in a location list.
};

/// Reads a range list or a location list of either version, entry by entry.
class AddressListCursor
{
  public:
    /// Begins a list.
    /// @param unit The unit it belongs to.
    /// @param list Which kind of list it is.
    /// @param offset Where it begins: Attribute::asOffset().
    /// @return The cursor, or why there is nothing to read.
    [[nodiscard]] static Expected<AddressListCursor> of(Unit const& unit, ListKind list, uint64_t offset);

    /// The next entry.
    /// @return The entry, nothing at the list's end, or why it cannot be read; the cursor is then of no more
    ///         use.
    [[nodiscard]] Expected<std::optional<ListEntry>> next();

  private:
    AddressListCursor(Unit const& unit, ListKind list, ByteReader reader, uint64_t base) noexcept:
        _unit { &unit }, _reader { reader }, _base { base }, _list { list }
    {
    }

    /// next() for .debug_ranges and .debug_loc.
    [[nodiscard]] Expected<std::optional<ListEntry>> nextOfVersion4();

    /// next() for .debug_rnglists and .debug_loclists.
    [[nodiscard]] Expected<std::optional<ListEntry>> nextOfVersion5();

    /// Reads an address, or the number of one.
    [[nodiscard]] Expected<uint64_t> readAddress();
    [[nodiscard]] Expected<uint64_t> readIndexedAddress();

    /// Reads the expression that ends an entry of a location list, and completes the entry.
    [[nodiscard]] Expected<std::optional<ListEntry>> complete(ListEntry entry);

    /// The entry of a range that counts from the base.
    [[nodiscard]] ListEntry fromBase(AddressRange const& offsets) const noexcept;

    Unit const* _unit;
    ByteReader _reader;
    uint64_t _base; ///< What offsets count from; it may be dead.
    ListKind _list;
};

/// Whether ranges that nearly touch become one.
enum class Joining : uint8_t
{
    No,
    Yes,
};

/// Sorts @p ranges and joins those that overlap, touch, or lie so close that no function fits between.
/// @param ranges The ranges.
void join(std::vector<AddressRange>& ranges);

/// Collects ranges and counts them against the limits.
class RangeCollector
{
  public:
    /// Collects nothing yet.
    /// @param limits Limits::addressRanges bounds what is kept, Limits::addressRangesRead what is read.
    /// @param joining Whether the ranges are joined before they count as kept.
    RangeCollector(Limits const& limits, Joining joining) noexcept:
        _kept { limits.addressRanges }, _read { limits.addressRangesRead }, _joining { joining }
    {
    }

    /// Takes what an entry of a list gives.
    /// @param entry The entry, which counts as read whatever it gives.
    /// @param unit The unit it belongs to, for the error.
    /// @return Nothing, or LimitReached.
    [[nodiscard]] Expected<void> add(ListEntry const& entry, Unit const& unit);

    /// Hands over what was collected, joined if so asked. What it gives counts against what may still be
    /// kept.
    /// @param unit The unit it belongs to, for the error.
    /// @return The ranges, or LimitReached.
    [[nodiscard]] Expected<std::vector<AddressRange>> take(Unit const& unit);

    /// Whether a limit was met, after which nothing is taken any more. Reading may give LimitReached for
    /// other reasons, which are those of one unit.
    [[nodiscard]] bool isFull() const noexcept { return _isFull; }

    /// How many ranges the joins so far were given, one that went through several counted in each: their
    /// cost.
    [[nodiscard]] uint64_t joinedRanges() const noexcept { return _joinedRanges; }

  private:
    /// Joins what is collected.
    void joinAll();

    /// The failure to take more.
    [[nodiscard]] std::unexpected<Error> refuse(Unit const& unit) noexcept;

    std::vector<AddressRange> _ranges {};
    uint32_t _kept; ///< How many may still be kept.
    uint32_t _read; ///< How many may still be read.
    Joining _joining;
    bool _isFull = false;
    uint64_t _joinedRanges = 0;
};

/// Reads the ranges of an entry, as rangesOf() gives them.
/// @param entry The entry.
/// @param collector What takes them, those before a failure too.
/// @return Nothing, or why they cannot be read; LimitReached if the collector takes no more.
[[nodiscard]] Expected<void> readRanges(Entry const& entry, RangeCollector& collector);

} // namespace isoline::dwarf::detail
