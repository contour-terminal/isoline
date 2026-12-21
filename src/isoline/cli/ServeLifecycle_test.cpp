// SPDX-License-Identifier: Apache-2.0
// `isoline serve`'s lifecycle (P14b D9, Task 15), in-process: a loopback listener, a handler of the test's,
// and termination requests the test makes (never a signal to this process). Every wait is bounded.
#include <core/async/Task.hpp>
#include <core/http/Body.hpp>
#include <core/http/HttpServer.hpp>
#include <core/http/Message.hpp>
#include <core/net/ISocket.hpp>
#include <core/net/PlatformLoop.hpp>
#include <core/net/Sockets.hpp>
#include <core/net/TerminationRequests.hpp>
#include <core/net/testing/CoroTestSupport.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/cli/ComponentSupport.hpp>
#include <isoline/cli/ServeLifecycle.hpp>
#include <isoline/cli/VerbArguments.hpp>

using isoline::cli::ServeEnd;
using isoline::cli::ServeLifecycleOptions;
using isoline::cli::serveUntilTerminated;
using namespace std::chrono_literals;

namespace
{

/// How long any one step of a case may take.
constexpr auto StepLimit = std::chrono::milliseconds { 5000 };

/// Termination requests the test makes: what `waitForRequest` answers once asked.
class FakeTerminationRequests final: public core::net::ITerminationRequests
{
  public:
    explicit FakeTerminationRequests(core::net::EventLoop& loop) noexcept: _loop { &loop } {}

    /// Makes @p request.
    void ask(core::net::TerminationRequest request) { _requests.push_back(request); }

    [[nodiscard]] core::async::Task<std::expected<core::net::TerminationRequest, core::net::NetError>>
    waitForRequest() override
    {
        while (_requests.empty())
            co_await _loop->delay(1ms);
        auto const request = _requests.front();
        _requests.pop_front();
        co_return request;
    }

    void acknowledge() noexcept override { ++acknowledged; }

    std::size_t acknowledged = 0; ///< acknowledge()'s calls.

  private:
    core::net::EventLoop* _loop;
    std::deque<core::net::TerminationRequest> _requests;
};

/// Answers every request `200 ok\n`, once the test opens its gate (open by default).
class GatedHandler final: public core::http::IHttpHandler
{
  public:
    explicit GatedHandler(core::net::EventLoop& loop) noexcept: _loop { &loop } {}

    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::OutgoingResponse>> handle(
        core::http::IncomingRequest request) override
    {
        ++entered;
        request.body.reset();
        while (!isOpen)
            co_await _loop->delay(1ms);
        ++answered;
        auto response = core::http::OutgoingResponse {};
        response.head.status = 200;
        response.body = std::make_unique<core::http::BufferBodySource>("ok\n");
        co_return response;
    }

    bool isOpen = true;       ///< Whether requests are answered.
    std::size_t entered = 0;  ///< The requests handed to it.
    std::size_t answered = 0; ///< The requests it answered.

  private:
    core::net::EventLoop* _loop;
};

/// A raw HTTP/1.1 client over one loopback connection.
class Client
{
  public:
    /// Connects to 127.0.0.1:@p port.
    [[nodiscard]] static core::async::Task<std::optional<Client>> connect(core::net::EventLoop* loop,
                                                                          uint16_t port)
    {
        auto socket = co_await core::net::connect(loop, "127.0.0.1", port);
        if (!socket)
            co_return std::nullopt;
        co_return Client { std::move(*socket) };
    }

    /// Sends @p text as it is.
    [[nodiscard]] core::async::Task<bool> send(std::string text)
    {
        auto const bytes = std::as_bytes(std::span { text.data(), text.size() });
        auto written = std::size_t { 0 };
        while (written < bytes.size())
        {
            auto const result = co_await _socket->write(bytes.subspan(written));
            if (!result || *result == 0)
                co_return false;
            written += *result;
        }
        co_return true;
    }

    /// Sends a keep-alive `GET /`.
    [[nodiscard]] core::async::Task<bool> get() { return send("GET / HTTP/1.1\r\nHost: test\r\n\r\n"); }

    /// Reads one response whose body has a Content-Length: its status line and body; none when the
    /// connection ended first.
    [[nodiscard]] core::async::Task<std::optional<std::string>> response()
    {
        while (true)
        {
            auto const end = _buffer.find("\r\n\r\n");
            if (end != std::string::npos)
            {
                auto const head = _buffer.substr(0, end);
                auto length = std::size_t { 0 };
                if (auto const at = head.find("content-length: "); at != std::string::npos)
                    length = std::stoul(head.substr(at + 16));
                else if (auto const upper = head.find("Content-Length: "); upper != std::string::npos)
                    length = std::stoul(head.substr(upper + 16));
                if (_buffer.size() >= end + 4 + length)
                {
                    auto answer = head.substr(9, 3) + "|" + _buffer.substr(end + 4, length);
                    _buffer.erase(0, end + 4 + length);
                    co_return answer;
                }
            }
            if (!co_await fill())
                co_return std::nullopt;
        }
    }

    /// Whether the server closed the connection: a read that ends it, with no byte before.
    [[nodiscard]] core::async::Task<bool> closedByServer()
    {
        auto const before = _buffer.size();
        auto const more = co_await fill();
        co_return !more && _buffer.size() == before;
    }

    /// Closes the connection.
    void close() noexcept { _socket->close(); }

  private:
    explicit Client(std::unique_ptr<core::net::ISocket> socket) noexcept: _socket { std::move(socket) } {}

    /// Reads what arrives into the buffer.
    /// @return Whether anything arrived (false: end of stream or an error).
    [[nodiscard]] core::async::Task<bool> fill()
    {
        auto chunk = std::array<std::byte, 4096> {};
        auto const read = co_await _socket->read(chunk);
        if (!read || *read == 0)
            co_return false;
        for (auto const byte: std::span { chunk }.first(*read))
            _buffer.push_back(static_cast<char>(byte));
        co_return true;
    }

    std::unique_ptr<core::net::ISocket> _socket;
    std::string _buffer;
};

/// The serve under test: a loopback listener, the handler and the termination requests, its end once it ends.
class ServeWorld
{
  public:
    explicit ServeWorld(ServeLifecycleOptions options = {})
    {
        auto listener = core::net::listen(loop, "127.0.0.1", 0);
        REQUIRE(listener.has_value());
        _listener = std::move(*listener);
        port = _listener->boundPort();
        loop.spawn(serve(this, std::move(options)));
    }

    ServeWorld(ServeWorld const&) = delete;
    ServeWorld& operator=(ServeWorld const&) = delete;
    ServeWorld(ServeWorld&&) = delete;
    ServeWorld& operator=(ServeWorld&&) = delete;

    ~ServeWorld()
    {
        // The serve ends before what it borrows goes.
        handler.isOpen = true;
        if (!end)
        {
            termination.ask(core::net::TerminationRequest::Terminate);
            std::ignore = within(waitForEnd(this), StepLimit);
        }
    }

    /// Runs @p task on the loop, bounded by @p limit.
    [[nodiscard]] bool within(core::async::Task<void> task, std::chrono::milliseconds limit = StepLimit)
    {
        return core::net::testing::blockOnWithin(loop, std::move(task), limit);
    }

    /// Waits until the serve ended.
    [[nodiscard]] static core::async::Task<void> waitForEnd(ServeWorld* world)
    {
        while (!world->end)
            co_await world->loop.delay(1ms);
    }

    core::net::PlatformLoop loop {};
    FakeTerminationRequests termination { loop };
    GatedHandler handler { loop };
    uint16_t port = 0;
    std::optional<ServeEnd> end {};

  private:
    [[nodiscard]] static core::async::Task<void> serve(ServeWorld* world, ServeLifecycleOptions options)
    {
        world->end = co_await serveUntilTerminated(
            &world->loop, world->_listener.get(), &world->handler, &world->termination, std::move(options));
    }

    std::unique_ptr<core::net::IListener> _listener;
};

/// The loop's monotonic now.
[[nodiscard]] auto now(core::net::EventLoop const& loop)
{
    return loop.clock().now();
}

} // namespace

TEST_CASE("Serve.idleKeepAliveClosedAtOnce")
{
    auto world = ServeWorld {};
    auto const step = [](ServeWorld* world) -> core::async::Task<void> {
        auto client = co_await Client::connect(&world->loop, world->port);
        REQUIRE(client.has_value());
        auto const sent = co_await client->get();
        REQUIRE(sent);
        auto const answer = co_await client->response();
        REQUIRE(answer.has_value());
        CHECK(*answer == "200|ok\n");
        // The connection is idle, kept alive; then the operator asks the process to end.
        auto const asked = now(world->loop);
        world->termination.ask(core::net::TerminationRequest::Interrupt);
        auto const closed = co_await client->closedByServer();
        CHECK(closed);
        CHECK(now(world->loop) - asked < 100ms);
        co_await ServeWorld::waitForEnd(world);
        CHECK(now(world->loop) - asked < 1s);
    };
    REQUIRE(world.within(step(&world)));
    REQUIRE(world.end.has_value());
    CHECK(world.end->request == core::net::TerminationRequest::Interrupt);
    CHECK(world.end->closedIdle == 1);
    CHECK(world.end->closedAtTimeout == 0);
}

TEST_CASE("Serve.terminationDrainsInFlight")
{
    auto world = ServeWorld {};
    world.handler.isOpen = false;
    auto const step = [](ServeWorld* world) -> core::async::Task<void> {
        auto client = co_await Client::connect(&world->loop, world->port);
        REQUIRE(client.has_value());
        auto const sent = co_await client->get();
        REQUIRE(sent);
        auto const entered = co_await core::net::testing::waitUntil(
            &world->loop, [world] { return world->handler.entered == 1; });
        REQUIRE(entered);
        world->termination.ask(core::net::TerminationRequest::Terminate);
        co_await world->loop.delay(50ms);
        // Draining: the request in flight is let finish, and nothing new is accepted.
        CHECK_FALSE(world->end.has_value());
        auto const late = co_await Client::connect(&world->loop, world->port);
        CHECK_FALSE(late.has_value());
        world->handler.isOpen = true;
        auto const answer = co_await client->response();
        REQUIRE(answer.has_value());
        CHECK(*answer == "200|ok\n");
        // Its connection is closed once the response is written.
        auto const closed = co_await client->closedByServer();
        CHECK(closed);
        co_await ServeWorld::waitForEnd(world);
    };
    REQUIRE(world.within(step(&world)));
    REQUIRE(world.end.has_value());
    CHECK(world.end->request == core::net::TerminationRequest::Terminate);
    CHECK(world.end->closedAtTimeout == 0);
    CHECK(world.end->abandoned == 0);
}

TEST_CASE("Serve.drainTimeoutClosesWhatRemains")
{
    auto world = ServeWorld { ServeLifecycleOptions { .drainTimeout = 200ms } };
    world.handler.isOpen = false;
    auto const step = [](ServeWorld* world) -> core::async::Task<void> {
        auto client = co_await Client::connect(&world->loop, world->port);
        REQUIRE(client.has_value());
        auto const sent = co_await client->get();
        REQUIRE(sent);
        auto const entered = co_await core::net::testing::waitUntil(
            &world->loop, [world] { return world->handler.entered == 1; });
        REQUIRE(entered);
        auto const asked = now(world->loop);
        world->termination.ask(core::net::TerminationRequest::Interrupt);
        auto const closed = co_await client->closedByServer();
        CHECK(closed);
        CHECK(now(world->loop) - asked >= 200ms);
        // The handler answers at last, into a closed connection.
        world->handler.isOpen = true;
        co_await ServeWorld::waitForEnd(world);
    };
    REQUIRE(world.within(step(&world)));
    REQUIRE(world.end.has_value());
    CHECK(world.end->closedAtTimeout == 1);
}

TEST_CASE("Serve.connectionCap")
{
    auto world = ServeWorld { ServeLifecycleOptions { .maxConnections = 2 } };
    auto const step = [](ServeWorld* world) -> core::async::Task<void> {
        auto first = co_await Client::connect(&world->loop, world->port);
        auto second = co_await Client::connect(&world->loop, world->port);
        REQUIRE(first.has_value());
        REQUIRE(second.has_value());
        auto const sentFirst = co_await first->get();
        REQUIRE(sentFirst);
        auto const sentSecond = co_await second->get();
        REQUIRE(sentSecond);
        auto const answeredFirst = co_await first->response();
        REQUIRE(answeredFirst.has_value());
        auto const answeredSecond = co_await second->response();
        REQUIRE(answeredSecond.has_value());
        // The third connects (the backlog takes it) but is not served while two are held.
        auto third = co_await Client::connect(&world->loop, world->port);
        REQUIRE(third.has_value());
        auto const sentThird = co_await third->get();
        REQUIRE(sentThird);
        co_await world->loop.delay(200ms);
        CHECK(world->handler.entered == 2);
        first->close();
        auto const answer = co_await third->response();
        REQUIRE(answer.has_value());
        CHECK(*answer == "200|ok\n");
        CHECK(world->handler.entered == 3);
    };
    REQUIRE(world.within(step(&world)));
}

TEST_CASE("Serve.slowlorisClosed")
{
    auto options = ServeLifecycleOptions {};
    options.http.headTimeout = 200ms;
    auto world = ServeWorld { std::move(options) };
    auto const step = [](ServeWorld* world) -> core::async::Task<void> {
        auto client = co_await Client::connect(&world->loop, world->port);
        REQUIRE(client.has_value());
        // One byte of a head, then nothing: answered 408 by the head timeout, and closed.
        auto const sent = co_await client->send("G");
        REQUIRE(sent);
        auto const answer = co_await client->response();
        REQUIRE(answer.has_value());
        CHECK(answer->starts_with("408|"));
        CHECK(world->handler.entered == 0);
    };
    REQUIRE(world.within(step(&world)));
}

TEST_CASE("ServeOptions.parse")
{
    using isoline::cli::parseDuration;
    using isoline::cli::parseListenAddress;
    auto const v4 = parseListenAddress("127.0.0.1:8080");
    REQUIRE(v4.has_value());
    CHECK(v4->host == "127.0.0.1");
    CHECK(v4->port == 8080);
    auto const v6 = parseListenAddress("[::1]:0");
    REQUIRE(v6.has_value());
    CHECK(v6->host == "::1");
    CHECK(v6->port == 0);
    CHECK_FALSE(parseListenAddress("127.0.0.1").has_value());
    CHECK_FALSE(parseListenAddress("localhost:80").has_value());
    CHECK_FALSE(parseListenAddress("127.0.0.1:65536").has_value());
    CHECK_FALSE(parseListenAddress("[::1:80").has_value());

    CHECK(parseDuration("500ms") == std::chrono::milliseconds { 500 });
    CHECK(parseDuration("10s") == std::chrono::milliseconds { 10'000 });
    CHECK(parseDuration("2m") == std::chrono::milliseconds { 120'000 });
    CHECK_FALSE(parseDuration("10").has_value());
    CHECK_FALSE(parseDuration("s").has_value());
    CHECK_FALSE(parseDuration("1h").has_value());
    CHECK_FALSE(parseDuration("99999999999999999999s").has_value());
    // A count that fits, whose milliseconds do not.
    CHECK(parseDuration("99999999999999m").error() == "'99999999999999m' is too long");
}

TEST_CASE("ServeOptions.lifecycle")
{
    // Each row: --max-connections and --drain-timeout as given (empty: the default), and the refusal; none
    // where the options are taken.
    struct Row
    {
        std::string_view connections;
        std::string_view drain;
        std::string_view refusal;
    };
    using isoline::cli::VerbOption;
    for (auto const& [connections, drain, refusal]:
         { Row { "", "", "" },
           Row { "0", "", "--max-connections 0: not a count of at least 1" },
           Row { "many", "", "--max-connections many: not a count of at least 1" },
           Row { "", "soon", "--drain-timeout 'soon' is not a duration: a count and ms, s or m" } })
    {
        auto arguments =
            isoline::cli::VerbArguments { .input = "service.wasm", .options = {}, .trailing = {} };
        if (!connections.empty())
            arguments.options[static_cast<std::size_t>(VerbOption::MaxConnections)] =
                std::string { connections };
        if (!drain.empty())
            arguments.options[static_cast<std::size_t>(VerbOption::DrainTimeout)] = std::string { drain };
        auto const options = isoline::cli::serveLifecycleOptionsFrom(arguments);
        if (refusal.empty())
        {
            REQUIRE(options.has_value());
            CHECK(options->maxConnections == 1024);
            CHECK(options->drainTimeout == std::chrono::seconds { 10 });
        }
        else
            CHECK(options.error() == refusal);
    }
}

TEST_CASE("Serve.stdinReadsEof")
{
    // A service's standard input is at its end at once (D9): the service world gives it none to read.
    auto loop = core::net::PlatformLoop {};
    auto input = isoline::cli::ClosedStandardInput {};
    auto read = std::optional<std::expected<core::net::StreamRead, core::net::NetError>> {};
    auto const step = [](isoline::cli::ClosedStandardInput* stream,
                         std::optional<std::expected<core::net::StreamRead, core::net::NetError>>* out)
        -> core::async::Task<void> {
        *out = co_await stream->read(4096);
    };
    REQUIRE(core::net::testing::blockOnWithin(loop, step(&input, &read), StepLimit));
    REQUIRE(read.has_value());
    REQUIRE(read->has_value());
    CHECK((*read)->bytes.empty());
    CHECK((*read)->end == core::net::InputEnd::Reached);
}

TEST_CASE("ServeOptions.byteSize")
{
    using isoline::cli::parseByteSize;
    CHECK(parseByteSize("4GiB") == uint64_t { 4 } << 30);
    CHECK(parseByteSize("64MiB") == uint64_t { 64 } << 20);
    CHECK(parseByteSize("512B") == 512);
    CHECK_FALSE(parseByteSize("4G").has_value());
    CHECK_FALSE(parseByteSize("GiB").has_value());
    CHECK_FALSE(parseByteSize("2048GiB").has_value());
}
