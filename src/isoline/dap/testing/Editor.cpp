// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/testing/Editor.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>
#include <iterator>
#include <utility>

#include <isoline/dap/Framing.hpp>
#include <isoline/json/Reader.hpp>
#include <isoline/json/Writer.hpp>

namespace isoline::dap::testing
{

namespace
{
    /// How long a message may take. Only a test that fails waits so long.
    constexpr auto Patience = std::chrono::seconds { 60 };

    bool isEvent(json::Value const& message, std::string_view name)
    {
        return message["type"].asString() == "event" && message["event"].asString() == name;
    }
} // namespace

Editor::Editor(Options options):
    stream { options.capacity },
    _client { std::move(options.client) },
    _session {
        stream, _launcher, clock, { .limits = options.limits, .embedderRules = options.embedderRules }
    }
{
    _launcher.whileLoading = std::move(options.whileLoading);
    _threads.emplace_back([this] { _session.read(); });
    _threads.emplace_back([this] { _session.serve(); });
    _threads.emplace_back([this, beforeRun = std::move(options.beforeRun)] {
        if (beforeRun)
            beforeRun();
        _end = _session.run();
        _isRunOver = true;
    });
}

Editor::~Editor()
{
    stream.close();
}

int64_t Editor::send(std::string_view command, json::Value arguments)
{
    auto const seq = ++_sent;
    auto const body = json::write(json::Object { { "seq", seq },
                                                 { "type", "request" },
                                                 { "command", command },
                                                 { "arguments", std::move(arguments) } });
    stream.send(std::format("Content-Length: {}\r\n\r\n{}", body.size(), body));
    return seq;
}

void Editor::take(std::chrono::seconds most)
{
    _received += stream.awaitWritten(most);
    while (true)
    {
        auto const header = _received.find("\r\n\r\n");
        if (header == std::string::npos)
            return;
        auto const begin = header + 4;
        auto const length = static_cast<std::size_t>(std::stoul(_received.substr(16, header - 16)));
        if (_received.size() < begin + length)
            return;
        auto message = json::read(std::string_view { _received }.substr(begin, length));
        REQUIRE(message.has_value());
        _unread.push_back(*std::move(message));
        _received.erase(0, begin + length);
    }
}

json::Value Editor::await(std::string_view what, std::function<bool(json::Value const&)> const& isIt)
{
    while (true)
    {
        if (auto const found = std::ranges::find_if(_unread, isIt); found != _unread.end())
        {
            auto message = std::move(*found);
            _unread.erase(found);
            return message;
        }
        auto const before = _unread.size();
        take(Patience);
        if (_unread.size() == before && _received.empty())
        {
            auto had = std::string {};
            for (auto const& message: _unread)
                had += json::write(message) + "\n";
            FAIL("no " << what << " came, but\n" << had);
        }
    }
}

json::Value Editor::response(int64_t seq)
{
    return await(std::format("response to {}", seq),
                 [&](json::Value const& message) { return message["request_seq"].asInteger() == seq; });
}

json::Value Editor::ask(std::string_view command, json::Value arguments)
{
    return response(send(command, std::move(arguments)));
}

json::Value Editor::event(std::string_view name)
{
    auto const message = await(name, [&](json::Value const& each) { return isEvent(each, name); });
    return message["body"];
}

void Editor::awaitOutput(std::string_view category, std::string_view text)
{
    auto output = std::string {};
    while (!output.contains(text))
    {
        auto const message =
            await(std::format("output `{}` after `{}`", text, output), [&](json::Value const& each) {
                return isEvent(each, "output") && each["body"]["category"].asString() == category;
            });
        output += textAt(message, { "body", "output" });
    }
}

bool Editor::hasEvent(std::string_view name)
{
    take(std::chrono::seconds { 0 });
    return std::ranges::any_of(_unread, [&](json::Value const& each) { return isEvent(each, name); });
}

std::vector<json::Value> Editor::rest()
{
    take(std::chrono::seconds { 0 });
    auto messages = std::vector<json::Value>(std::make_move_iterator(_unread.begin()),
                                             std::make_move_iterator(_unread.end()));
    _unread.clear();
    return messages;
}

void Editor::launch(std::string_view program, json::Object arguments)
{
    auto features = _client;
    features.set("adapterID", "isoline");
    auto const initialized = ask("initialize", std::move(features));
    CHECK(initialized["success"].isTrue());
    arguments.set("program", program);
    static_cast<void>(send("launch", std::move(arguments)));
    static_cast<void>(event("initialized"));
}

void Editor::run(std::string_view program, json::Object arguments)
{
    launch(program, std::move(arguments));
    auto const configured = ask("configurationDone");
    CHECK(configured["success"].isTrue());
    static_cast<void>(event("process"));
}

SessionEnd Editor::join()
{
    _threads.clear();
    return _end.end;
}

std::string textAt(json::Value const& value, std::vector<std::string_view> const& path)
{
    auto const* at = &value;
    for (auto const name: path)
        at = &(*at)[name];
    return std::string { at->asString().value_or("?") };
}

json::Object threadOne()
{
    return { { "threadId", 1 } };
}

bool isSuccess(json::Value const& message)
{
    return message["success"].isTrue();
}

} // namespace isoline::dap::testing
