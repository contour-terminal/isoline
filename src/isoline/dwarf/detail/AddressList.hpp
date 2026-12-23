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

/// How many ranges may still be read, and kept.
struct RangeBudget
{
    uint32_t kept; ///< Those that lead to code.
    uint32_t read; ///< All, with those that give nothing.

    /// The budget that @p limits give.
    explicit RangeBudget(Limits const& limits) noexcept:
        kept { limits.addressRanges }, read { limits.addressRangesRead }
    {
    }
};

/// The ranges of an entry, as rangesOf() gives them.
/// @param entry The entry.
/// @param budget What may be read, lowered by what was.
/// @return The ranges, or why they cannot be read; LimitReached once the budget is spent.
[[nodiscard]] Expected<std::vector<AddressRange>> readRanges(Entry const& entry, RangeBudget& budget);

} // namespace isoline::dwarf::detail
