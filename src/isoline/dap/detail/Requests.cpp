// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/Requests.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/json/ReadError.hpp>
#include <isoline/json/Reader.hpp>

namespace isoline::dap::detail
{

namespace
{
    constexpr auto Blanks = std::string_view { " \t\r\n" };

    /// The end of the string that begins at @p begin, past its closing quote; the text's end where it has
    /// none.
    std::size_t endOfString(std::string_view text, std::size_t begin)
    {
        auto position = begin + 1;
        while (position < text.size() && text[position] != '"')
            position += text[position] == '\\' ? 2 : 1;
        return std::min(position + 1, text.size());
    }

    /// Finds a member of the object @p text begins with, without reading the rest of it as JSON, so that a
    /// message that is broken or beyond the limits can be answered by its number.
    /// @param text The message.
    /// @param name The member.
    /// @return Its value, null where there is none, or it is neither a number nor a string.
    json::Value salvage(std::string_view text, std::string_view name)
    {
        auto const quoted = std::format("\"{}\"", name);
        auto depth = std::size_t { 0 };
        auto position = std::size_t { 0 };
        while (position < text.size())
        {
            auto const character = text[position];
            if (character != '"')
            {
                if (character == '{' || character == '[')
                    ++depth;
                else if ((character == '}' || character == ']') && depth != 0)
                    --depth;
                ++position;
                continue;
            }
            auto const end = endOfString(text, position);
            auto const word = text.substr(position, end - position);
            position = end;
            auto const colon = text.find_first_not_of(Blanks, end);
            if (depth != 1 || colon == std::string_view::npos || text[colon] != ':' || word != quoted)
                continue;
            auto const begin = text.find_first_not_of(Blanks, colon + 1);
            if (begin == std::string_view::npos)
                return {};
            auto const valueEnd =
                text[begin] == '"' ? endOfString(text, begin) : text.find_first_of(" \t\r\n,}]", begin);
            return json::read(text.substr(begin, valueEnd - begin), { .maxDepth = 0 })
                .value_or(json::Value {});
        }
        return {};
    }

    BadMessage badMessage(std::string_view text, std::string why)
    {
        auto const command = salvage(text, "command");
        return { .seq = salvage(text, "seq").asInteger(),
                 .command = std::string { command.asString().value_or("") },
                 .why = std::move(why) };
    }

    bool isOfKind(json::Value const& value, MemberKind kind)
    {
        switch (kind)
        {
            case MemberKind::Boolean: return value.asBoolean() != json::Truth::NoBoolean;
            case MemberKind::Integer: return value.asInteger().has_value();
            case MemberKind::String: return value.asString().has_value();
            case MemberKind::Array: return value.asArray() != nullptr;
            case MemberKind::Object: break;
        }
        return value.asObject() != nullptr;
    }

    RequestError wrongKind(std::string_view name, MemberKind kind)
    {
        return { .code = RequestErrorCode::WrongKind,
                 .detail = std::format(
                     "`{}` must be {}", name, MemberKindTable[static_cast<std::size_t>(kind)].words) };
    }
} // namespace

std::expected<Request, BadMessage> readRequest(std::string_view text, Limits const& limits)
{
    auto message = json::read(text, jsonLimits(limits));
    if (!message.has_value())
        return std::unexpected { badMessage(text, json::describe(message.error())) };
    if (message->asObject() == nullptr)
        return std::unexpected { BadMessage { .why = "it is no object" } };
    auto const seq = (*message)["seq"].asInteger();
    auto const command = (*message)["command"].asString();
    auto const bad = [&](std::string_view why) {
        return std::unexpected { BadMessage {
            .seq = seq, .command = std::string { command.value_or("") }, .why = std::string { why } } };
    };
    if (!seq.has_value())
        return bad("its `seq` is no integer");
    auto const type = (*message)["type"].asString();
    // The server asks the client nothing: these answer nobody, and get no answer.
    if (type == "response" || type == "event")
        return std::unexpected { BadMessage { .why = std::format("it is of the type `{}`", *type) } };
    if (type != "request")
        return bad("its `type` is not `request`");
    if (!command.has_value())
        return bad("its `command` is no string");
    auto request = Request { .seq = *seq, .command = std::string { *command } };
    if (auto* const arguments = message->asObject()->find("arguments"); arguments != nullptr)
        request.arguments = std::move(*arguments);
    return request;
}

std::expected<void, RequestError> checkArguments(Request const& request, CommandRow const& row)
{
    if (!request.arguments.isNull() && request.arguments.asObject() == nullptr)
        return std::unexpected { wrongKind("arguments", MemberKind::Object) };
    for (auto const& member: row.members)
    {
        auto const& value = request.arguments[member.name];
        if (value.isNull())
        {
            if (member.presence == Presence::Required)
                return std::unexpected { RequestError { .code = RequestErrorCode::MissingMember,
                                                        .detail = std::string { member.name } } };
        }
        else if (!isOfKind(value, member.kind))
            return std::unexpected { wrongKind(member.name, member.kind) };
    }
    return {};
}

std::string describe(RequestError const& error)
{
    auto const& row = RequestErrorTable[static_cast<std::size_t>(error.code)];
    return std::format("{}{}{}", row.before, error.detail, row.after);
}

json::Object success(Request const& request, json::Value body)
{
    auto response = json::Object { { "type", "response" },
                                   { "request_seq", request.seq },
                                   { "command", request.command },
                                   { "success", true } };
    if (!body.isNull())
        response.set("body", std::move(body));
    return response;
}

json::Object failure(int64_t seq, std::string_view command, RequestError const& error)
{
    auto const& row = RequestErrorTable[static_cast<std::size_t>(error.code)];
    auto const sentence = describe(error);
    // Most editors show a person `message`, whatever the specification calls it: the sentence, but for the
    // words the protocol itself gives a meaning.
    return { { "type", "response" },
             { "request_seq", seq },
             { "command", command },
             { "success", false },
             { "message", row.word.empty() ? std::string_view { sentence } : row.word },
             { "body",
               json::Object { { "error",
                                json::Object { { "id", std::to_underlying(error.code) + 1 },
                                               { "format", sentence },
                                               { "showUser", row.showUser == ShowUser::Yes } } } } } };
}

json::Object event(std::string_view name, json::Value body)
{
    auto message = json::Object { { "type", "event" }, { "event", name } };
    if (!body.isNull())
        message.set("body", std::move(body));
    return message;
}

json::Object outputEvent(OutputCategory category, std::string_view text)
{
    return event("output",
                 json::Object { { "category", OutputCategoryTable[static_cast<std::size_t>(category)].name },
                                { "output", text } });
}

json::Object capabilities()
{
    auto all = json::Object {};
    for (auto const& row: CommandTable)
        if (!row.capability.empty())
            all.set(std::string { row.capability }, true);
    for (auto const& row: CapabilityTable)
        all.set(std::string { row.name }, row.support == Support::Yes);
    auto filters = json::Array {};
    for (auto const& row: ExceptionFilterTable)
        filters.emplace_back(json::Object { { "filter", row.name },
                                            { "label", row.label },
                                            { "description", row.description },
                                            { "default", row.byDefault == Stops::Yes } });
    all.set("exceptionBreakpointFilters", std::move(filters));
    return all;
}

} // namespace isoline::dap::detail
