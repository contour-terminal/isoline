// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/symbols/InlinedCalls.hpp>
#include <isoline/symbols/LineIndex.hpp>
#include <isoline/symbols/SourceFiles.hpp>

namespace isoline::symbols
{

/// Code of a line in one function: that of a row at which the line begins as a statement, or of a row behind
/// it that goes on with the same line.
struct StatementCode
{
    uint32_t line = 0; ///< The line.
    /// The module offset of the row that begins the statement. It tells the inlined call the code belongs to.
    uint32_t statement = 0;
    /// The module offset of the first row of its run: the rows of the line that no other line interrupts.
    uint32_t run = 0;
    uint32_t column = 0;         ///< The column of the row that begins the statement, from 1; 0 if not known.
    debug::OffsetRange range {}; ///< The code.

    /// Equal when all are.
    [[nodiscard]] bool operator==(StatementCode const&) const noexcept = default;
};

/// The code of lines of a file in a function. Code of no line (line 0) belongs to none, but does not end a
/// statement either.
/// @param lines The function's rows.
/// @param files The file's numbers in their table, rising.
/// @param isWanted Whether a line is wanted; it is asked by rising offset.
/// @return The code, by rising offset, none overlapping another.
[[nodiscard]] std::vector<StatementCode> statementsIn(FunctionLines const& lines,
                                                      std::span<SourceFiles::Use const> files,
                                                      std::function<bool(uint32_t)> const& isWanted);

/// Tells whether code of a function can be stopped at. Asked by rising offset, it looks at each instruction
/// once, however much dead code there is.
class LiveCode
{
  public:
    /// Asks about a function that the module defines.
    /// @param lines Its rows.
    /// @param map The module's code, which must outlive this.
    /// @param stepBudget How many instructions may be looked at; afterwards what is left. It must outlive
    /// this.
    LiveCode(FunctionLines const& lines, debug::CodeMap const& map, uint64_t& stepBudget) noexcept;

    /// Whether a breakpoint for some code has a place: an instruction in it that can be reached, or, for code
    /// in the prologue, one behind that. Else the code is dead, and the next instruction that is not would be
    /// in another statement, which may run where this one never does.
    /// @param code The code.
    /// @return true if it has.
    [[nodiscard]] bool has(StatementCode const& code);

  private:
    /// The first stop from @p offset on; nothing if none follows in the function.
    [[nodiscard]] std::optional<uint32_t> stopFrom(uint32_t offset);

    debug::CodeMap const* _map;
    uint64_t* _stepBudget;
    uint32_t _function;
    uint32_t _setUpEnd;            ///< The end of the prologue; 0 without one.
    std::optional<uint32_t> _from; ///< The offset _stop was looked up for.
    std::optional<uint32_t> _stop; ///< The first stop from there on.
};

/// A place for a breakpoint on a line.
struct LinePlace
{
    uint32_t line = 0;   ///< The line.
    uint32_t offset = 0; ///< The module offset of the instruction to stop at.
};

/// The places of lines in a function, for each line and for each inlined copy of it apart: as many as every
/// way over the line needs to pass one, and one for each copy of its code (placesOnEveryWay()).
///
/// Where the calls are not known each statement counts as a copy of its own. A client then stops more often
/// than it needs to, at the places it would have with the calls known, and others.
/// @param lines The function's rows.
/// @param code The code of the lines: statementsIn().
/// @param calls The inlined calls of the unit; null if they are not known.
/// @param map The module's code.
/// @param stepBudget How many instructions may be looked at; afterwards what is left.
/// @return The places, in no order, some perhaps twice; none for a line whose code is dead. Nothing if
///         @p stepBudget did not suffice.
[[nodiscard]] std::optional<std::vector<LinePlace>> placesOf(FunctionLines const& lines,
                                                             std::span<StatementCode const> code,
                                                             InlinedCalls const* calls,
                                                             debug::CodeMap const& map,
                                                             uint64_t& stepBudget);

} // namespace isoline::symbols
