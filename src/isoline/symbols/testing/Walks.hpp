// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/debug/Debugger.hpp>

namespace isoline::symbols::testing
{

/// Where a line or a function gets a breakpoint.
enum class StartPlaces : uint8_t
{
    First, ///< At the first place alone: what stops the guest after it are the steps.
    /// Also wherever code of the line begins again in the same function, as one who sets it at the
    /// instruction would: the line has no place there.
    EveryPiece,
};

/// Where a walk begins.
struct Start
{
    std::string_view function {}; ///< The name of a function,
    std::string_view line {};     ///< or else what stands in a line.
    StartPlaces places = StartPlaces::First;
};

/// A walk through a guest, and what a person who takes it sees at each stop, the first included: how many
/// frames there are, the innermost function and its line.
struct Walk
{
    std::string_view name;                ///< What it shows.
    std::string_view guest;               ///< The guest (tests/debug-guests/).
    std::string_view source;              ///< The file it begins in.
    Start start;                          ///< Where the breakpoint is.
    std::vector<debug::ResumeKind> steps; ///< The steps from there.
    std::vector<std::string> seen;        ///< Each stop, such as "2 main: return 0;".
};

/// The walks, for every client that steps: the driver by itself, and a debug server.
[[nodiscard]] std::vector<Walk> walks();

} // namespace isoline::symbols::testing
