// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string_view>
#include <vector>

#include <isoline/dap/testing/Editor.hpp>
#include <isoline/json/Value.hpp>

namespace isoline::dap::testing
{

/// A request that sets breakpoints, or clears them.
struct BreakpointsRequest
{
    std::string_view command; ///< Its command.
    json::Object arguments;   ///< Its arguments.
};

/// The request for breakpoints where functions begin.
/// @param names The functions; none clears those there are.
[[nodiscard]] BreakpointsRequest atFunctions(std::vector<std::string_view> const& names);

/// The request for a breakpoint at a line of a source of the debug guests.
/// @param source The file's name.
/// @param text What stands in the line; empty for no breakpoint.
[[nodiscard]] BreakpointsRequest atLine(std::string_view source, std::string_view text);

/// Launches a program with breakpoints, and waits for its first stop, which is at one.
void stopAt(Editor& editor, std::string_view program, BreakpointsRequest const& request);

} // namespace isoline::dap::testing
