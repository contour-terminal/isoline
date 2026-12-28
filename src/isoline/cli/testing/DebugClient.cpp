// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/testing/DebugClient.hpp>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <format>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/json/Reader.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>

namespace isoline::cli::testing
{

namespace
{
    /// What stands before the length of a message, and what ends its header.
    constexpr auto LengthField = std::string_view { "Content-Length: " };
    constexpr auto HeaderEnd = std::string_view { "\r\n\r\n" };
} // namespace

int64_t DebugClient::send(std::string_view command, json::Value arguments)
{
    ++_sent;
    auto const text = json::write(json::Object { { "seq", _sent },
                                                 { "type", "request" },
                                                 { "command", std::string { command } },
                                                 { "arguments", std::move(arguments) } });
    _wire.send(std::format("{}{}{}{}", LengthField, text.size(), HeaderEnd, text));
    return _sent;
}

void DebugClient::take(std::string_view what)
{
    auto const bytes = _wire.receive();
    if (bytes.empty())
        throw std::runtime_error { std::format("no {} came", what) };
    _received += bytes;
    while (true)
    {
        auto const header = _received.find(HeaderEnd);
        if (header == std::string::npos)
            return;
        // Whatever else is written to the client's stream breaks the protocol, and shows here.
        if (!_received.starts_with(LengthField))
            throw std::runtime_error { std::format("this is no message: {}", _received) };
        auto length = std::size_t { 0 };
        std::from_chars(_received.data() + LengthField.size(), _received.data() + header, length);
        auto const begin = header + HeaderEnd.size();
        if (_received.size() < begin + length)
            return;
        auto message = json::read(std::string_view { _received }.substr(begin, length));
        if (!message.has_value())
            throw std::runtime_error { "a message is no JSON" };
        _received.erase(0, begin + length);
        if ((*message)["event"].asString() == "output")
            _outputs.push_back((*message)["body"]);
        else
            _unread.push_back(*std::move(message));
    }
}

json::Value DebugClient::await(std::string_view what, std::function<bool(json::Value const&)> const& isIt)
{
    while (true)
    {
        auto const found = std::ranges::find_if(_unread, isIt);
        if (found != _unread.end())
        {
            auto message = std::move(*found);
            _unread.erase(found);
            return message;
        }
        take(what);
    }
}

json::Value DebugClient::response(int64_t seq)
{
    return await(std::format("response to {}", seq),
                 [&](json::Value const& message) { return message["request_seq"].asInteger() == seq; });
}

json::Value DebugClient::ask(std::string_view command, json::Value arguments)
{
    return response(send(command, std::move(arguments)));
}

json::Value DebugClient::event(std::string_view name)
{
    auto message = await(name, [&](json::Value const& each) { return each["event"].asString() == name; });
    return message["body"];
}

bool DebugClient::asks(std::string_view command, json::Value arguments)
{
    auto const answer = ask(command, std::move(arguments));
    return answer["success"].isTrue();
}

std::string DebugClient::stopReason()
{
    auto const stopped = event("stopped");
    return std::string { stopped["reason"].asString().value_or("") };
}

int64_t DebugClient::exitCode()
{
    auto const exited = event("exited");
    return exited["exitCode"].asInteger().value_or(-1);
}

void DebugClient::initialize()
{
    static_cast<void>(ask("initialize", json::Object { { "adapterID", "isoline" } }));
}

int64_t DebugClient::launch(json::Object arguments)
{
    initialize();
    auto const seq = send("launch", std::move(arguments));
    static_cast<void>(event("initialized"));
    return seq;
}

std::optional<json::Value> DebugClient::refusalOf(json::Object arguments)
{
    initialize();
    auto const seq = send("launch", std::move(arguments));
    auto message = await("answer to the launch", [&](json::Value const& each) {
        return each["event"].asString() == "initialized" || each["request_seq"].asInteger() == seq;
    });
    return message["event"].asString().has_value() ? std::nullopt : std::optional { std::move(message) };
}

DebugClient::End DebugClient::runToEnd()
{
    static_cast<void>(ask("configurationDone"));
    auto const code = exitCode();
    static_cast<void>(event("terminated"));
    static_cast<void>(ask("disconnect"));
    return { .exitCode = code,
             .output = outputOf("stdout"),
             .error = outputOf("stderr"),
             .console = outputOf("console") };
}

std::string DebugClient::outputOf(std::string_view category) const
{
    auto text = std::string {};
    for (auto const& each: _outputs)
        if (each["category"].asString() == category)
            text += each["output"].asString().value_or("");
    return text;
}

} // namespace isoline::cli::testing
