// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/dwarf/Unit.hpp>

namespace isoline::dwarf
{

/// A unit whose code an AddressIndex does not know, or not all of it.
struct LeftOutUnit
{
    Unit const* unit = nullptr; ///< The unit.
    Error error {};             ///< The first thing in it that cannot be read.
};

/// Which unit describes the code at an address.
///
/// Building it reads the root entry of each unit with the unit's ranges. Only a unit whose root gives none
/// that can be read is read whole, for the ranges of its functions. What cannot be read is left out, and
/// leftOut() names the units.
class AddressIndex
{
  public:
    /// The units leftOut() names at most.
    static constexpr auto MaxLeftOut = std::size_t { 256 };

    /// Builds the index.
    /// @param info The debug information, which must outlive the index.
    /// @return The index; LimitReached if the units together have more than Limits::addressRanges ranges,
    /// those of
    ///         one unit that nearly touch being one, or name more than Limits::addressRangesRead.
    [[nodiscard]] static Expected<AddressIndex> of(DebugInfo const& info);

    /// The unit that describes the code at an address.
    ///
    /// Several may: a template or an inline function that two sources share is described by the units of
    /// both. Then it is the unit whose code reaches the least far around the address without a gap, and the
    /// first one of these. An address between two functions may give the unit of both.
    ///
    /// Functions of one unit up to 3 bytes apart count as one piece of code. In WebAssembly no function fits
    /// between them. In the code of a machine one of another unit may, and an address in it may then give the
    /// unit of its neighbours.
    /// @param pc The address.
    /// @return The unit, which lives as long as the DebugInfo; nullptr if none does.
    [[nodiscard]] Unit const* unitOf(uint64_t pc) const noexcept;

    /// The units that are not in the index, or not with all of their code: of a version that is not read, or
    /// damaged. Where unitOf() finds nothing it may be because of them.
    /// @return The first MaxLeftOut of them, in their order.
    [[nodiscard]] std::span<LeftOutUnit const> leftOut() const noexcept { return _leftOut; }

    /// How many units are not in the index, or not with all of their code.
    /// @return The number, which may be larger than leftOut() has room for.
    [[nodiscard]] uint64_t leftOutCount() const noexcept { return _leftOutCount; }

    /// How much memory the index keeps on the heap.
    /// @return The bytes, which do not change.
    [[nodiscard]] uint64_t keptBytes() const noexcept
    {
        return (_rows.capacity() * sizeof(Row)) + (_leftOut.capacity() * sizeof(LeftOutUnit));
    }

  private:
    /// Addresses that lead to one unit.
    struct Row
    {
        AddressRange range {};      ///< The addresses.
        Unit const* unit = nullptr; ///< The unit.
    };

    AddressIndex() = default;

    /// Makes of ranges in any order, which may overlap, rows in the order of addresses that do not.
    [[nodiscard]] static std::vector<Row> separate(std::vector<Row> ranges);

    std::vector<Row> _rows {};            ///< By address, none overlapping another.
    std::vector<LeftOutUnit> _leftOut {}; ///< At most MaxLeftOut.
    uint64_t _leftOutCount = 0;
};

} // namespace isoline::dwarf
