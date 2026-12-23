// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <vector>

#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/dwarf/Unit.hpp>

namespace isoline::dwarf
{

/// Which unit describes the code at an address.
///
/// Building it reads the root entry of each unit with the unit's ranges. Only a unit whose root gives none
/// that can be read is read whole, for the ranges of its functions.
class AddressIndex
{
  public:
    /// Builds the index. Units that cannot be read are left out, and of a damaged unit counts what can be
    /// read.
    /// @param info The debug information, which must outlive the index.
    /// @return The index; LimitReached if the units together have more than Limits::addressRanges ranges,
    ///         or name more than Limits::addressRangesRead with those that were dropped.
    [[nodiscard]] static Expected<AddressIndex> of(DebugInfo const& info);

    /// The unit that describes the code at an address.
    ///
    /// Several may: a template or an inline function that two sources share is described by the units of
    /// both. Then it is the unit whose range around the address is the shortest, and the first one of these.
    /// @param pc The address.
    /// @return The unit, which lives as long as the DebugInfo; nullptr if none does.
    [[nodiscard]] Unit const* unitOf(uint64_t pc) const noexcept;

    /// How much memory the index keeps on the heap.
    /// @return The bytes, which do not change.
    [[nodiscard]] uint64_t keptBytes() const noexcept { return _rows.capacity() * sizeof(Row); }

  private:
    /// Addresses that lead to one unit.
    struct Row
    {
        AddressRange range {};      ///< The addresses.
        Unit const* unit = nullptr; ///< The unit.
    };

    explicit AddressIndex(std::vector<Row> rows) noexcept;

    /// Makes of ranges in any order, which may overlap, rows in the order of addresses that do not.
    [[nodiscard]] static std::vector<Row> separate(std::vector<Row> ranges);

    std::vector<Row> _rows; ///< By address, none overlapping another.
};

} // namespace isoline::dwarf
