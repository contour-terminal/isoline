// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Unit.hpp>

namespace isoline::symbols::detail
{

/// Which inlined call the code of a unit, or of one function, belongs to.
class InlinedCalls
{
  public:
    /// The answer for code that no inlined call has: the function's own.
    static constexpr auto None = uint32_t { 0 };

    /// Reads all entries of a unit, once.
    /// @param info The debug information.
    /// @param unit One of its units.
    /// @param map The module's code.
    /// @param readBudget How many bytes of all sections may be decoded for it.
    /// @return The calls, those without code left out; LimitReached beyond @p readBudget and beyond
    ///         dwarf::Limits::addressRanges; or why an entry cannot be read.
    [[nodiscard]] static dwarf::Expected<InlinedCalls> of(dwarf::DebugInfo const& info,
                                                          dwarf::Unit const& unit,
                                                          debug::CodeMap const& map,
                                                          uint64_t readBudget);

    /// Reads the entries of one function, once. Only for its code at() is good then.
    /// @param info The debug information.
    /// @param function The function's entry, at depth 1.
    /// @param map The module's code.
    /// @param readBudget As for a unit.
    /// @return As for a unit.
    [[nodiscard]] static dwarf::Expected<InlinedCalls> of(dwarf::DebugInfo const& info,
                                                          dwarf::Entry const& function,
                                                          debug::CodeMap const& map,
                                                          uint64_t readBudget);

    /// The innermost inlined call at a place.
    /// @param offset The module offset.
    /// @return The place of its entry (DW_TAG_inlined_subroutine) in .debug_info, or None.
    [[nodiscard]] uint32_t at(uint32_t offset) const noexcept;

    /// How much memory it takes.
    /// @return The bytes.
    [[nodiscard]] uint64_t keptBytes() const noexcept
    {
        return sizeof(InlinedCalls) + (_rows.capacity() * sizeof(Row));
    }

  private:
    /// Code of one call, and of none inlined in it.
    struct Row
    {
        debug::OffsetRange range {};
        uint32_t entry = None;
    };

    explicit InlinedCalls(std::vector<Row> rows) noexcept: _rows { std::move(rows) } {}

    std::vector<Row> _rows; ///< By offset, none overlapping another.
};

} // namespace isoline::symbols::detail
