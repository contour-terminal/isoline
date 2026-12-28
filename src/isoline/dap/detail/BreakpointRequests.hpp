// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <span>
#include <vector>

#include <isoline/dap/Protocol.hpp>
#include <isoline/dap/detail/Breakpoints.hpp>
#include <isoline/dap/detail/ClientPositions.hpp>
#include <isoline/json/Value.hpp>

/// @file
/// The three requests that set breakpoints, between JSON and Breakpoints.

namespace isoline::dap::detail
{

/// What a client asks to be set.
struct BreakpointRequest
{
    BreakpointGroup group {};              ///< Which breakpoints it replaces.
    std::vector<AskedBreakpoint> asked {}; ///< By what.
};

/// Reads such a request. Nothing of one that is wrong is taken, so that no breakpoint is lost unseen.
/// @param kind What it sets breakpoints for.
/// @param arguments Its arguments.
/// @param positions How the client counts.
/// @return It; or why it is refused.
[[nodiscard]] std::expected<BreakpointRequest, RequestError> readBreakpointRequest(
    BreakpointKind kind, json::Value const& arguments, ClientPositions const& positions);

/// The body of the answer.
/// @param states What became of the breakpoints.
/// @param positions How the client counts.
[[nodiscard]] json::Object breakpointAnswer(std::span<BreakpointState const> states,
                                            ClientPositions const& positions);

} // namespace isoline::dap::detail
