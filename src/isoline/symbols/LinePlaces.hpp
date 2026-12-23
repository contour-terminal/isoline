// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/symbols/InlinedCalls.hpp>
#include <isoline/symbols/LineIndex.hpp>
#include <isoline/symbols/SourceFiles.hpp>

namespace isoline::symbols
{

/// A range of lines of one file, as one line table names the file.
struct WantedLines
{
    std::span<SourceFiles::Use const> files; ///< The file's numbers, all of one table.
    uint32_t first = 0;                      ///< The first line, from 1.
    uint32_t last = 0;                       ///< The last line.
};

/// A place for a breakpoint, and the row of the line it is for.
struct LinePlace
{
    uint32_t line = 0; ///< The line.
    uint32_t row = 0;  ///< The module offset of the row, which tells the inlined call it belongs to.
    uint32_t run = 0;  ///< That of the first of the rows of this line that follow each other.
    uint32_t stop = 0; ///< The module offset of the instruction to stop at.
};

/// The places at which the lines wanted begin in a function: for each row that begins a statement of one of
/// them, the instruction to stop at.
///
/// A row in the function's prologue has its place at the prologue's end. Any other row's is the first
/// instruction the debugger can stop at in its run of the line. If there is none, the code there is dead, and
/// the row has no place: the next stop would be in another statement, which may run where this one never
/// does.
/// @param lines The function's rows.
/// @param wanted The lines.
/// @param map The module's code.
/// @return The places, by rising row.
[[nodiscard]] std::vector<LinePlace> placesIn(FunctionLines const& lines,
                                              WantedLines const& wanted,
                                              debug::CodeMap const& map);

/// Picks from the places of one line in one function those a breakpoint goes to: one for each inlined copy of
/// the line, and one for the function's own code, each time the first. Where the calls are not known it is
/// each run of the line: a copy that is not told apart is stopped at more often, but none is missed.
/// @param places The places, by rising row.
/// @param calls The inlined calls of the unit; null if they are not known.
/// @return The offsets to stop at, rising, each once.
[[nodiscard]] std::vector<uint32_t> onePerCopy(std::span<LinePlace const> places, InlinedCalls const* calls);

} // namespace isoline::symbols
