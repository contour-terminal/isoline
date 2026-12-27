// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <optional>
#include <string>

#include <isoline/dap/Debuggee.hpp>
#include <isoline/debug/PausedGuest.hpp>

namespace isoline::dap::detail
{

/// The trap or the exception a guest stopped for.
struct StoppedException
{
    std::string id {};          ///< What kind it is: `trap`, or the exception's tag.
    std::string description {}; ///< It, in words.
};

/// Describes what a guest stopped for. Used while it is paused.
/// @param guest The guest.
/// @param program Its program, which knows a component's trap better.
/// @param nameBytes The most of a tag's name that is shown.
/// @return Nothing where the stop is not for a trap or a throw.
[[nodiscard]] std::optional<StoppedException> describeException(debug::PausedGuest& guest,
                                                                IDebuggee const& program,
                                                                std::size_t nameBytes);

} // namespace isoline::dap::detail
