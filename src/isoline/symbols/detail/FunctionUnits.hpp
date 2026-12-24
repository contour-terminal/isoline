// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Unit.hpp>

namespace isoline::symbols::detail
{

/// Which units may describe a function, as the ranges of their roots tell: the one way from a function to its
/// lines, its entries and its name.
///
/// It is a hint: a unit may name code that it does not describe, such as [0, n) for what a linker dropped or
/// a function whose other compilation the linker kept. Only LineIndex::visit() tells that a unit's line table
/// has rows for a function that count, and only its entries what they describe. The units come in their own
/// order, so that the first one whose rows count is the one that ISymbolSource::placesOf() takes.
class FunctionUnits
{
  public:
    /// Reads the ranges of each unit's root. A unit that cannot be read is left out.
    ///
    /// A unit whose root names no code, or whose ranges cannot be read or are too many, may describe any
    /// function. No compiler seen writes one.
    /// @param info The debug information, which must outlive the result.
    /// @param map The module's code.
    /// @param memoryBudget How many bytes the ranges may take; and dwarf::Limits::addressRanges bounds them.
    /// @param readBudget How many bytes may be decoded for them.
    FunctionUnits(dwarf::DebugInfo const& info,
                  debug::CodeMap const& map,
                  uint64_t memoryBudget,
                  uint64_t readBudget);

    /// How much memory it takes if no unit says which code it describes.
    /// @param info The debug information.
    /// @return The bytes, which no budget makes fewer.
    [[nodiscard]] static uint64_t leastBytes(dwarf::DebugInfo const& info) noexcept
    {
        return info.units().size() * sizeof(Wide);
    }

    /// The units that may describe a function.
    /// @param function The function, which the module defines.
    /// @return The units, in their order, each once.
    [[nodiscard]] std::vector<dwarf::Unit const*> candidates(uint32_t function) const;

    /// How much memory it takes on the heap.
    /// @return The bytes.
    [[nodiscard]] uint64_t keptBytes() const noexcept
    {
        return (_exact.capacity() * sizeof(Exact)) + (_wide.capacity() * sizeof(Wide));
    }

  private:
    /// A unit that names code of one function.
    struct Exact
    {
        uint32_t function = 0;
        uint32_t unit = 0; ///< Its number.
    };

    /// A unit that names code of more than one, or that may.
    struct Wide
    {
        debug::OffsetRange range {};
        uint32_t unit = 0; ///< Its number.
    };

    dwarf::DebugInfo const* _info; ///< Never null.
    debug::CodeMap _map;           ///< A copy shares the module's code.
    std::vector<Exact> _exact;     ///< By function, those of one in the order of the units.
    std::vector<Wide> _wide;       ///< In the order of the units.
};

} // namespace isoline::symbols::detail
