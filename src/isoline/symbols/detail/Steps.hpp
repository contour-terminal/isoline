// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/symbols/detail/CodeFunctions.hpp>

namespace isoline::symbols::detail
{

/// Which way a step goes, as seen from a frame.
enum class StepWay : uint8_t
{
    In,   ///< To the next line, or into a call.
    Over, ///< To the next line.
    Out,  ///< To the caller of an inlined copy.
};

/// The code of a function that a step goes on within.
///
/// A step ends in two kinds of places. One is where a line begins as a statement, in the code of the frame
/// itself or of one it is inlined in. The other is the start of an inlined copy (InlinedCopy::start), which
/// is where the line of its call begins, whether a statement does there or not; a call without a line has no
/// such place. So it goes on
/// - in code of no line, in rows that begin no statement, and in code that begins in the middle of a row;
/// - over or out, in all code of copies that the frame is not in, but for the start: optimised copies lie in
///   several parts, and coming to a later one is no call. A step in shows what runs, and ends at any
///   statement there: a compiler describes all turns of a loop it unrolled by one copy with one start;
/// - in all rows of the line it begins at, as a loop's header has some before and some behind the body, and
///   at the start of copies called on that line, unless it goes in;
/// - for a step out, in all of the frame's code but the copy's start, which a loop may come to again.
/// @param code The function.
/// @param frame The frame the step is seen from: a copy's number, or FunctionCode::Itself, which no step out
///              is seen from.
/// @param way Which way it goes.
/// @param isLine Tells whether a line is the one that the frame stands on.
/// @return The ranges, by offset, none touching another.
[[nodiscard]] std::vector<debug::OffsetRange> codeOfStep(FunctionCode const& code,
                                                         uint32_t frame,
                                                         StepWay way,
                                                         std::function<bool(FileLine const&)> const& isLine);

} // namespace isoline::symbols::detail
