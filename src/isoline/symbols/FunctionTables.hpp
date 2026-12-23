// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/symbols/LineIndex.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::symbols
{

/// Which line tables may describe a function, as the ranges of the units' roots tell.
///
/// It is a hint: a unit may name code that it does not describe, such as [0, n) for what a linker dropped or
/// a function whose other compilation the linker kept. Only LineIndex::visit() tells that a table has rows
/// for a function that count. The tables come in an order in which the first that has them is the one that
/// ISymbolSource::placesOf() takes, but for damaged debug information.
class FunctionTables
{
  public:
    /// Reads the ranges of each unit's root. Units that cannot be read are left out, and so are those whose
    /// root names no code, which every compiler seen writes.
    /// @param info The debug information.
    /// @param lines Its line tables.
    /// @param map The module's code.
    /// @param memoryBudget How many bytes it may take.
    /// @return It; TooLarge beyond @p memoryBudget and dwarf::Limits::addressRanges.
    [[nodiscard]] static std::expected<FunctionTables, SymbolError> of(dwarf::DebugInfo const& info,
                                                                       LineIndex const& lines,
                                                                       debug::CodeMap const& map,
                                                                       uint64_t memoryBudget);

    /// The tables that may describe a function.
    /// @param function The function.
    /// @param body Its body.
    /// @return The tables: first those of units that name exactly its body, then those that name more.
    [[nodiscard]] std::vector<uint32_t> candidates(uint32_t function, debug::OffsetRange const& body) const;

    /// How much memory it takes on the heap.
    /// @return The bytes.
    [[nodiscard]] uint64_t keptBytes() const noexcept
    {
        return (_exact.capacity() * sizeof(Exact)) + (_wide.capacity() * sizeof(Wide));
    }

  private:
    /// A unit that names one function.
    struct Exact
    {
        uint32_t function = 0;
        uint32_t table = 0;
    };

    /// A unit that names code of more than one.
    struct Wide
    {
        debug::OffsetRange range {};
        uint32_t table = 0;
    };

    std::vector<Exact> _exact; ///< By function, those of one in the order of the units.
    std::vector<Wide> _wide;   ///< In the order of the units.
};

} // namespace isoline::symbols
