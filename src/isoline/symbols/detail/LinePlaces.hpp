// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/symbols/detail/InlinedCalls.hpp>
#include <isoline/symbols/detail/LineIndex.hpp>
#include <isoline/symbols/detail/SourceFiles.hpp>

namespace isoline::symbols::detail
{

/// What a row of a line table says of the statement it is in.
enum class RowMark : uint8_t
{
    None,      ///< It is in no statement of its line: none of the run's rows up to it begins one.
    Continues, ///< It goes on with a statement.
    Begins,    ///< It begins one.
};

/// Code of a line, that of one row.
struct LineCode
{
    uint32_t line = 0; ///< The line.
    /// The module offset of the row that begins the statement; without one, of the first row of the run. It
    /// tells the inlined call the code belongs to.
    uint32_t statement = 0;
    /// The module offset of the first row of its run: the rows of the line that no other line interrupts.
    uint32_t run = 0;
    uint32_t column = 0;          ///< The row's column, from 1; 0 if not known.
    RowMark mark = RowMark::None; ///< What the row says of its statement.
    debug::OffsetRange range {};  ///< The code.

    /// Equal when all are.
    [[nodiscard]] bool operator==(LineCode const&) const noexcept = default;
};

/// The code of lines of a file in a function, whatever its rows say of statements: copiesIn() tells what of
/// it counts. Code of no line (line 0) belongs to none, but does not end a statement either.
/// @param lines The function's rows.
/// @param files The file's numbers in their table, rising.
/// @param isWanted Whether a line is wanted; it is asked by rising offset.
/// @return The code, by rising offset, none overlapping another.
[[nodiscard]] std::vector<LineCode> codeIn(FunctionLines const& lines,
                                           std::span<SourceFiles::Use const> files,
                                           std::function<bool(uint32_t)> const& isWanted);

/// Code of a line, and which copy of the line it is.
struct CopyCode
{
    LineCode code {}; ///< The code.
    uint32_t copy =
        0; ///< The inlined call, as InlinedCalls::at() has it; or the statement, if calls are not known.
};

/// Whether the inlined calls must be known to find the places of code: if a line has more rows than one that
/// begins a statement, any of them may be in a copy of its own.
/// @param code The code of lines in a function: codeIn().
/// @return true if so.
[[nodiscard]] bool needsCalls(std::span<LineCode const> code);

/// Tells the copies of lines apart, and drops the code that is in no statement.
///
/// A compiler marks a row as a statement only where the line changes. Of copies of an inlined function that
/// follow each other, as in `put(1); put(2);`, the first alone has such a row for a function's one line. So
/// an inlined copy begins a statement at its first row of the line too, if that goes on with the statement of
/// another copy or if none of its rows begins one.
/// @param code The code of lines in a function: codeIn().
/// @param calls The inlined calls of the unit; null if they are not known. Then each statement is a copy.
/// @return The code that counts, in the same order.
[[nodiscard]] std::vector<CopyCode> copiesIn(std::span<LineCode const> code, InlinedCalls const* calls);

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
    [[nodiscard]] bool has(LineCode const& code);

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
/// @param code The code of the lines: copiesIn().
/// @param map The module's code.
/// @param stepBudget How many instructions may be looked at; afterwards what is left.
/// @return The places, in no order, some perhaps twice; none for a line whose code is dead. Nothing if
///         @p stepBudget did not suffice.
[[nodiscard]] std::optional<std::vector<LinePlace>> placesOf(FunctionLines const& lines,
                                                             std::span<CopyCode const> code,
                                                             debug::CodeMap const& map,
                                                             uint64_t& stepBudget);

} // namespace isoline::symbols::detail
