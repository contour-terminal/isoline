// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/symbols/LineIndex.hpp>
#include <isoline/symbols/detail/CodeFunctions.hpp>

namespace isoline::symbols::detail
{

/// What a step does with a call that is inlined in the frame it is seen from.
enum class InlinedCode : uint8_t
{
    StopIn,   ///< It stops in it: a step into.
    PassOver, ///< It goes on in it: a step over.
};

/// The code of a function that a step by a line goes on within.
///
/// A step ends only where a line begins as a statement. So it also goes on in code of no line, in rows that
/// begin no statement, and in code of other frames or lines that begins in the middle of a row.
/// @param code The function.
/// @param copy The frame it is seen from: the number of a copy in the function, or FunctionCode::Itself.
/// @param isLine Tells whether a row is of the line that the frame stands on. All its rows in the frame's own
///               code belong to the step, as a loop's header has some before and some behind the body.
/// @param inlined What to do with the copies inlined in the frame.
/// @return The ranges, by offset, none touching another.
[[nodiscard]] std::vector<debug::OffsetRange> codeOfLine(FunctionCode const& code,
                                                         uint32_t copy,
                                                         std::function<bool(SourceRow const&)> const& isLine,
                                                         InlinedCode inlined);

/// The code of a function that a step out of an inlined copy goes on within: the copy's, and what follows
/// until a line begins as a statement.
/// @param code The function.
/// @param copy The number of the copy.
/// @return The ranges, by offset, none touching another.
[[nodiscard]] std::vector<debug::OffsetRange> codeOfCopy(FunctionCode const& code, uint32_t copy);

} // namespace isoline::symbols::detail
