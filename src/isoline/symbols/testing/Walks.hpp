// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <isoline/debug/Debugger.hpp>

namespace isoline::symbols::testing
{

/// Where a walk begins.
struct Start
{
    std::string_view function {}; ///< The name of a function,
    std::string_view line {};     ///< or else what stands in a line.
};

/// A walk through a guest, and what a person who takes it sees at each stop, the first included: how many
/// frames there are, the innermost function and its line.
struct Walk
{
    std::string_view name;                ///< What it shows.
    std::string_view guest;               ///< The guest (tests/debug-guests/).
    std::string_view source;              ///< The file it begins in.
    Start start;                          ///< Where the only breakpoint is: at the first place there.
    std::vector<debug::ResumeKind> steps; ///< The steps from there.
    std::vector<std::string> seen;        ///< Each stop, such as "2 main: return 0;".
};

/// The walks, for every client that steps: the driver by itself, and a debug server.
[[nodiscard]] std::vector<Walk> walks();

} // namespace isoline::symbols::testing
