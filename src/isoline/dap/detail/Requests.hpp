// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include <isoline/dap/Debuggee.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/Protocol.hpp>
#include <isoline/json/Value.hpp>

/// @file
/// A client's messages, read and checked, and the messages of the server, built.

namespace isoline::dap::detail
{

/// One request.
struct Request
{
    int64_t seq = 0;          ///< The client's number of it.
    std::string command {};   ///< What it asks for.
    json::Value arguments {}; ///< Its arguments; null where it has none.
};

/// A message that is no request.
struct BadMessage
{
    std::optional<int64_t>
        seq {};             ///< Its number, where that could be read all the same: it is answered then.
    std::string command {}; ///< Its command, where that could be read; else empty.
    std::string why {};     ///< What is wrong with it.
};

/// Reads one message of the client.
/// @param text Its bytes, any at all.
/// @param limits What reading it may cost.
/// @return The request.
[[nodiscard]] std::expected<Request, BadMessage> readRequest(std::string_view text, Limits const& limits);

/// Holds the arguments of @p request to its row: the members it must have, and the kinds of those it has.
/// @return Nothing; or which is missing or wrong.
[[nodiscard]] std::expected<void, RequestError> checkArguments(Request const& request, CommandRow const& row);

/// What a person is told of @p error.
[[nodiscard]] std::string describe(RequestError const& error);

/// The response to a request that was done.
/// @param request The request.
/// @param body What it gives; null for nothing.
[[nodiscard]] json::Object success(Request const& request, json::Value body);

/// The response to a request that failed.
/// @param seq The request's number.
/// @param command Its command.
/// @param error Why.
[[nodiscard]] json::Object failure(int64_t seq, std::string_view command, RequestError const& error);

/// An event.
/// @param name Its name.
/// @param body What it says; null for nothing.
[[nodiscard]] json::Object event(std::string_view name, json::Value body = {});

/// An `output` event.
/// @param category What the text is.
/// @param text The text.
[[nodiscard]] json::Object outputEvent(OutputCategory category, std::string_view text);

/// What the server tells a client of itself: every capability, and the filters of exceptions.
[[nodiscard]] json::Object capabilities();

} // namespace isoline::dap::detail
