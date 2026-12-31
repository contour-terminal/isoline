// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/ISocket.hpp>
#include <core/net/Sockets.hpp>
#include <core/net/TerminationRequests.hpp>
#include <core/net/testing/CoroTestSupport.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <ostream>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/cli/testing/FakeTerminationRequests.hpp>
#include <isoline/cli/testing/ToolWorld.hpp>

// `isoline serve` whole and in-process, for the tests: over a loopback port on a loop the test's client
// shares, with termination requests the test makes.
namespace isoline::cli::testing
{

/// How long any one step of a case may take.
inline constexpr auto StepLimit = std::chrono::milliseconds { 10'000 };

/// How a response's body ended.
enum class BodyEnd : uint8_t
{
    CutOff = 0, ///< The connection ended first.
    Whole,      ///< With its last chunk, or it had none to wait for.
};

/// What a request was answered with.
struct Answer
{
    std::string status {}; ///< The status code; empty: the connection ended before a response.
    std::string body {};   ///< The body's chunks, as far as they came.
    BodyEnd end = BodyEnd::CutOff;

    [[nodiscard]] bool operator==(Answer const&) const = default;
};

/// What Catch shows of an answer.
inline std::ostream& operator<<(std::ostream& out, Answer const& answer)
{
    return out << std::format(
               "{} '{}' {}", answer.status, answer.body, answer.end == BodyEnd::Whole ? "whole" : "cut off");
}

/// A whole answer of 200 with @p body.
[[nodiscard]] inline Answer ok(std::string body)
{
    return Answer { .status = "200", .body = std::move(body), .end = BodyEnd::Whole };
}

/// The answer in @p received, all the bytes of a connection that carried one response.
[[nodiscard]] inline Answer answerOf(std::string_view received)
{
    auto answer = Answer {};
    auto const head = received.find("\r\n\r\n");
    if (head == std::string_view::npos)
        return answer;
    answer.status = received.substr(std::string_view { "HTTP/1.1 " }.size(), 3);
    if (!received.substr(0, head).contains("chunked"))
    {
        answer.body = received.substr(head + 4);
        answer.end = BodyEnd::Whole;
        return answer;
    }
    auto rest = received.substr(head + 4);
    while (true)
    {
        auto const line = rest.find("\r\n");
        if (line == std::string_view::npos)
            return answer;
        auto size = std::size_t { 0 };
        auto const digits = rest.substr(0, line);
        std::from_chars(digits.data(), digits.data() + digits.size(), size, 16);
        rest.remove_prefix(line + 2);
        if (size == 0)
        {
            answer.end = BodyEnd::Whole;
            return answer;
        }
        answer.body += rest.substr(0, size);
        rest.remove_prefix(std::min(size + 2, rest.size()));
    }
}

/// One option of the command line.
struct Option
{
    VerbOption option;      ///< Which.
    std::string_view value; ///< Its value.
};

/// The call log's name of a request's start: its store is made, and its slot is held.
inline constexpr auto HandlerCalled = std::string_view { "wasi:http/handler" };

/// What a ServedVerb serves.
struct ServedService
{
    std::string text;                        ///< The component, in the text format.
    std::string_view engine = "interpreter"; ///< The engine it runs on.
    /// Changes the environment the verb runs in; none: nothing to change. Kept as long as the serve.
    std::function<void(ToolEnvironment&)> prepare {};
};

/// `isoline serve` of one component, in-process, and the client of its port, on one loop.
class ServedVerb
{
  public:
    /// Starts the serve and waits until it listens.
    /// @param service What it serves.
    /// @param options The options.
    ServedVerb(ServedService service, std::initializer_list<Option> options): _service { std::move(service) }
    {
        world.files.add("service.wat", _service.text);
        if (_service.prepare)
            _service.prepare(world.environment);
        world.environment.terminationRequests = [this](core::net::EventLoop& loop) {
            auto made = std::make_unique<FakeTerminationRequests>(loop);
            _termination = made.get();
            return made;
        };
        auto arguments = VerbArguments { .input = "service.wat", .options = {}, .trailing = {} };
        auto const set = [&arguments](Option const& option) {
            auto const index = static_cast<std::size_t>(option.option);
            if (rowOf(option.option).kind == OptionKind::Repeated)
                arguments.repeated[index].emplace_back(option.value);
            else
                arguments.options[index] = option.value;
        };
        set({ .option = VerbOption::Listen, .value = "127.0.0.1:0" });
        set({ .option = VerbOption::WasiCallLog, .value = "calls.txt" });
        set({ .option = VerbOption::Engine, .value = _service.engine });
        for (auto const& option: options)
            set(option);
        loop().spawn(serve(this, std::move(arguments)));
        auto const listens = eventually([this] { return _exit || port() != 0; });
        INFO(world.diagnostics.str());
        REQUIRE(listens);
        REQUIRE(!_exit);
    }

    ServedVerb(ServedVerb const&) = delete;
    ServedVerb& operator=(ServedVerb const&) = delete;
    ServedVerb(ServedVerb&&) = delete;
    ServedVerb& operator=(ServedVerb&&) = delete;

    /// Ends the serve, if the case did not.
    ~ServedVerb() { std::ignore = stop(); }

    /// Asks the serve to end, once, and waits until its drain began.
    void askToStop()
    {
        if (_exit || _termination == nullptr || std::exchange(_isAsked, true))
            return;
        _termination->ask(core::net::TerminationRequest::Terminate);
        CHECK(eventually([this] { return _exit || _termination->isHeard(); }));
    }

    /// Asks the serve to end, if it was not, and waits until it did.
    /// @return Its exit code; none: it did not end within StepLimit.
    [[nodiscard]] std::optional<ExitCode> stop()
    {
        askToStop();
        std::ignore = eventually([this] { return _exit.has_value(); });
        return _exit;
    }

    /// The flows the serve left on the loop, counted as it ended: those of its connections and its upstreams'
    /// that it gave up waiting for. None once it ended before the deadline of that wait.
    [[nodiscard]] std::size_t flowsLeft() const noexcept
    {
        return _flowsAtEnd - std::min(_flowsAtStart, _flowsAtEnd);
    }

    /// The WASI functions the service reached so far.
    [[nodiscard]] std::string calls() const { return world.files.text("calls.txt"); }

    /// Turns the loop until a request runs in its store.
    void untilOneRuns()
    {
        CHECK(eventually([this] { return calls().contains(HandlerCalled); }));
    }

    /// Asks for each of @p paths on a connection of its own, all at once.
    /// @return The answers, in the paths' order; one that did not come within StepLimit is empty.
    [[nodiscard]] std::vector<Answer> askAll(std::vector<std::string> const& paths)
    {
        auto received = std::make_shared<std::vector<std::string>>(paths.size());
        auto pending = std::make_shared<std::size_t>(paths.size());
        for (auto const index: std::views::iota(std::size_t { 0 }, paths.size()))
            loop().spawn(request(this, paths[index], received, index, pending));
        std::ignore = eventually([&pending] { return *pending == 0; });
        auto answers = std::vector<Answer> {};
        for (auto const& text: *received)
            answers.push_back(answerOf(text));
        return answers;
    }

    /// Asks for @p path. @return The answer.
    [[nodiscard]] Answer ask(std::string path) { return askAll({ std::move(path) }).front(); }

    /// Starts a request for @p path, whose answer nobody waits for. Returns once the serve sent @p prefix.
    [[nodiscard]] std::shared_ptr<std::vector<std::string>> start(std::string path, std::string_view prefix)
    {
        auto received = std::make_shared<std::vector<std::string>>(1);
        loop().spawn(request(this, std::move(path), received, 0, std::make_shared<std::size_t>(1)));
        CHECK(eventually([&] { return received->front().contains(prefix); }));
        return received;
    }

    /// Sends a request for @p path, the serve's first, and closes the connection once the serve runs it and
    /// sent @p prefix.
    void askAndLeave(std::string path, std::string prefix = {})
    {
        auto left = std::make_shared<std::size_t>(1);
        loop().spawn(leave(this, std::move(path), std::move(prefix), left));
        CHECK(eventually([&left] { return *left == 0; }));
    }

    /// Turns the loop until @p done holds. @return Whether it did within StepLimit.
    template <typename Predicate>
    [[nodiscard]] bool eventually(Predicate done)
    {
        auto const wait = [](core::net::EventLoop* on, Predicate* until) -> core::async::Task<void> {
            while (!(*until)())
                co_await on->delay(std::chrono::milliseconds { 1 });
        };
        return core::net::testing::blockOnWithin(loop(), wait(&loop(), &done), StepLimit);
    }

    /// Turns the loop for @p duration.
    void pause(std::chrono::milliseconds duration)
    {
        auto const until = now() + duration;
        std::ignore = eventually([this, until] { return now() >= until; });
    }

    /// The loop's time.
    [[nodiscard]] core::platform::SteadyTimePoint now() { return loop().clock().now(); }

    /// The loop the serve and its client run on.
    [[nodiscard]] core::net::EventLoop& loop() { return world.runtime.loop(); }

    std::string host = "test"; ///< The `Host` its client asks for.
    ToolWorld world {};        ///< The files, the diagnostics and the environment the verb runs in.

  protected:
    /// Asks for @p path and appends what arrives to @p received's @p index until the connection ends.
    [[nodiscard]] static core::async::Task<void> request(ServedVerb* self,
                                                         std::string path,
                                                         std::shared_ptr<std::vector<std::string>> received,
                                                         std::size_t index,
                                                         std::shared_ptr<std::size_t> pending)
    {
        auto const socket = co_await sent(self, std::move(path));
        auto chunk = std::array<std::byte, 1024> {};
        while (socket)
        {
            auto const read = co_await socket->read(chunk);
            if (!read || *read == 0)
                break;
            received->at(index).append(reinterpret_cast<char const*>(chunk.data()), *read);
        }
        --*pending;
    }

  private:
    /// The port in the serve's first line; 0: it wrote none yet.
    [[nodiscard]] uint16_t port() const
    {
        constexpr auto Prefix = std::string_view { "serving http://127.0.0.1:" };
        auto const text = world.diagnostics.str();
        auto const at = text.find(Prefix);
        auto port = uint16_t { 0 };
        if (at != std::string::npos)
            std::from_chars(text.data() + at + Prefix.size(), text.data() + text.size(), port);
        return port;
    }

    [[nodiscard]] static core::async::Task<void> serve(ServedVerb* self, VerbArguments arguments)
    {
        // Within the loop's turns both times, so that the flow that turns it counts in both or in neither.
        co_await self->loop().delay(std::chrono::milliseconds { 0 });
        self->_flowsAtStart = self->loop().spawnedCount();
        auto const exit = co_await isoline::cli::serveVerb(self->world.context(), std::move(arguments));
        self->_flowsAtEnd = self->loop().spawnedCount();
        self->_exit = exit;
    }

    /// Connects and sends a request for @p path. @return The connection; null: it failed.
    [[nodiscard]] static core::async::Task<std::unique_ptr<core::net::ISocket>> sent(ServedVerb* self,
                                                                                     std::string path)
    {
        auto socket = co_await core::net::connect(&self->loop(), "127.0.0.1", self->port());
        if (!socket)
            co_return nullptr;
        auto const text =
            std::format("GET {} HTTP/1.1\r\nHost: {}\r\nConnection: close\r\n\r\n", path, self->host);
        auto rest = std::as_bytes(std::span { text });
        while (!rest.empty())
        {
            auto const written = co_await (*socket)->write(rest);
            if (!written || *written == 0)
                co_return nullptr;
            rest = rest.subspan(*written);
        }
        co_return std::move(*socket);
    }

    [[nodiscard]] static core::async::Task<void> leave(ServedVerb* self,
                                                       std::string path,
                                                       std::string prefix,
                                                       std::shared_ptr<std::size_t> pending)
    {
        auto const socket = co_await sent(self, std::move(path));
        auto received = std::string {};
        auto chunk = std::array<std::byte, 1024> {};
        while (socket && !received.contains(prefix))
        {
            auto const read = co_await socket->read(chunk);
            if (!read || *read == 0)
                break;
            received.append(reinterpret_cast<char const*>(chunk.data()), *read);
        }
        while (!self->calls().contains(HandlerCalled))
            co_await self->loop().delay(std::chrono::milliseconds { 1 });
        if (socket)
            socket->close();
        --*pending;
    }

    FakeTerminationRequests* _termination = nullptr; ///< The verb's, while it serves.
    bool _isAsked = false;                           ///< Whether the serve was asked to end.
    std::optional<ExitCode> _exit {};
    std::size_t _flowsAtStart = 0; ///< The loop's flows before the serve, its own included.
    std::size_t _flowsAtEnd = 0;   ///< The same as it ended.
    ServedService _service;
};

} // namespace isoline::cli::testing
