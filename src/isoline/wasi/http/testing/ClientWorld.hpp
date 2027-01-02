// SPDX-License-Identifier: Apache-2.0
#pragma once
// The wasi:http client's test world (P14b Task 13): a real loop, loopback servers the test owns (plain or
// TLS, every wait bounded), a name table instead of DNS, the policed resolver and connector over a dialler
// that counts, and a store whose WasiHost has the wasi:http host over them.

#include <core/async/Task.hpp>
#include <core/http/Body.hpp>
#include <core/http/HttpServer.hpp>
#include <core/http/Message.hpp>
#include <core/net/IAsyncAddressResolver.hpp>
#include <core/net/IConnector.hpp>
#include <core/net/IListener.hpp>
#include <core/net/ITlsContext.hpp>
#include <core/net/IpSocketAddress.hpp>
#include <core/net/NetError.hpp>
#include <core/net/PlatformLoop.hpp>
#include <core/net/SocketAddress.hpp>
#include <core/net/Sockets.hpp>
#include <core/net/testing/CoroTestSupport.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/http/HttpTestRig.hpp>
#include <isoline/wasi/http/WasiHttp.hpp>
#include <isoline/wasi/policy/NetworkPolicy.hpp>
#include <isoline/wasi/policy/PolicedConnector.hpp>
#include <isoline/wasi/policy/PolicedResolver.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

namespace isoline::wasi::http::testing
{

/// How long a test waits for the loopback at most.
inline constexpr auto ClientDeadline = std::chrono::milliseconds { 10'000 };

/// The IPv4 address @p a.@p b.@p c.@p d.
[[nodiscard]] inline core::net::IpSocketAddress v4(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
    return core::net::IpSocketAddress { .address = core::net::Ipv4Address { .octets = { a, b, c, d } } };
}

/// A name table instead of DNS: each name answers its addresses, any other name is NameNotFound.
class NameTable final: public core::net::IAsyncAddressResolver
{
  public:
    /// @param names Each name and its addresses.
    explicit NameTable(std::map<std::string, std::vector<core::net::IpSocketAddress>> names):
        _names { std::move(names) }
    {
    }

    [[nodiscard]] core::async::Task<core::net::ResolveResult> resolve(std::string host,
                                                                      std::uint16_t port,
                                                                      core::net::EventLoop* /*loop*/) override
    {
        lookups.push_back(host);
        auto const found = _names.find(host);
        if (found == _names.end())
            co_return std::unexpected { core::net::makeNetError(core::net::NetErrorCode::NameNotFound) };
        auto endpoints = std::vector<core::net::ResolvedEndpoint> {};
        for (auto address: found->second)
        {
            address.port = port;
            endpoints.push_back(core::net::toEndpoint(address));
        }
        co_return endpoints;
    }

    std::vector<std::string> lookups; ///< The names asked for.

  private:
    std::map<std::string, std::vector<core::net::IpSocketAddress>> _names;
};

/// A connector that keeps what it dials, then dials it through another.
class CountingConnector final: public core::net::IConnector
{
  public:
    explicit CountingConnector(core::net::IConnector& inner) noexcept: _inner { &inner } {}

    [[nodiscard]] core::async::Task<core::net::SocketResult> connect(std::string host,
                                                                     std::uint16_t port,
                                                                     core::net::DialOptions options) override
    {
        dialled.push_back(host);
        if (auto const failure = failures.find(host); failure != failures.end())
            co_return std::unexpected { failure->second };
        co_return co_await _inner->connect(std::move(host), port, options);
    }

    std::vector<std::string> dialled;                    ///< The hosts dialled.
    std::map<std::string, core::net::NetError> failures; ///< Hosts whose dial fails as given, undialled.

  private:
    core::net::IConnector* _inner;
};

/// What a test server saw of one request.
struct SeenRequest
{
    std::string method;          ///< The method.
    std::string target;          ///< The request target.
    core::http::Fields fields;   ///< The head's fields.
    std::string body;            ///< The body.
    core::http::Fields trailers; ///< The trailers.
};

/// What a test server answers.
struct Reply
{
    uint16_t status = 200;                                        ///< The status.
    std::string body {};                                          ///< The body.
    std::vector<std::pair<std::string, std::string>> fields {};   ///< The head's fields.
    std::vector<std::pair<std::string, std::string>> trailers {}; ///< The trailers; with one, sent chunked.
};

/// How a test server treats a connection.
enum class ServerMode : uint8_t
{
    Answers, ///< Serves HTTP/1.1, every request answered with the reply.
    Silent,  ///< Accepts and holds the connection, never reading or writing a byte.
};

/// A loopback HTTP/1.1 server the test owns, on 127.0.0.1 and a port of the system's choice; TLS over a
/// server context when it has one.
class TestServer
{
  public:
    /// @param loop The loop it runs on (outlives it).
    /// @param reply What it answers.
    /// @param mode How it treats a connection.
    /// @param tls The server TLS context; none serves in the clear.
    TestServer(core::net::EventLoop& loop,
               Reply reply,
               ServerMode mode = ServerMode::Answers,
               std::shared_ptr<core::net::ITlsContext> tls = nullptr):
        _loop { &loop }, _handler { this, std::move(reply) }, _mode { mode }, _tls { std::move(tls) }
    {
        auto listener = core::net::listen(loop, "127.0.0.1", 0);
        REQUIRE(listener.has_value());
        _listener = std::move(*listener);
        auto const local = _listener->localEndpoint();
        REQUIRE(local.has_value());
        auto const address = core::net::toIpSocketAddress(*local);
        REQUIRE(address.has_value());
        _port = address->port;
        loop.spawn(acceptLoop(this));
    }

    TestServer(TestServer const&) = delete;
    TestServer& operator=(TestServer const&) = delete;
    TestServer(TestServer&&) = delete;
    TestServer& operator=(TestServer&&) = delete;

    ~TestServer()
    {
        _listener->close();
        _held.clear();
        std::ignore = _loop->runOnce(std::chrono::milliseconds { 0 });
    }

    /// The port it listens on.
    [[nodiscard]] uint16_t port() const noexcept { return _port; }

    std::vector<SeenRequest> seen; ///< Every request it read.
    std::size_t accepts = 0;       ///< The connections it accepted.

  private:
    /// Answers every request with the reply, recording it first.
    class Handler final: public core::http::IHttpHandler
    {
      public:
        Handler(TestServer* server, Reply reply): _server { server }, _reply { std::move(reply) } {}

        [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::OutgoingResponse>> handle(
            core::http::IncomingRequest request) override
        {
            auto record = SeenRequest { .method = std::string { request.head.method.text() },
                                        .target = std::string { request.head.target.text() },
                                        .fields = request.head.fields,
                                        .body = {},
                                        .trailers = {} };
            while (true)
            {
                auto chunk = co_await request.body->read(4096);
                if (!chunk)
                    co_return std::unexpected { std::move(chunk.error()) };
                for (auto const byte: chunk->bytes)
                    record.body.push_back(static_cast<char>(byte));
                if (chunk->end == core::http::BodyEnd::Reached)
                    break;
            }
            if (auto trailers = co_await request.body->trailers())
                record.trailers = std::move(*trailers);
            _server->seen.push_back(std::move(record));
            auto response = core::http::OutgoingResponse {};
            response.head.status = _reply.status;
            for (auto const& [name, value]: _reply.fields)
                std::ignore = response.head.fields.append(name, value);
            auto trailers = core::http::Fields {};
            for (auto const& [name, value]: _reply.trailers)
                std::ignore = trailers.append(name, value);
            response.body = std::make_unique<core::http::BufferBodySource>(_reply.body, std::move(trailers));
            co_return response;
        }

      private:
        TestServer* _server;
        Reply _reply;
    };

    /// Accepts until the listener closes.
    [[nodiscard]] static core::async::Task<void> acceptLoop(TestServer* server)
    {
        auto* const listener = server->_listener.get();
        while (true)
        {
            auto accepted = co_await listener->accept();
            if (!accepted)
                co_return;
            ++server->accepts;
            auto socket = std::move(*accepted);
            if (server->_tls)
                socket = server->_tls->wrap(std::move(socket), *server->_loop);
            if (server->_mode == ServerMode::Silent)
            {
                server->_held.push_back(std::move(socket));
                continue;
            }
            server->_loop->spawn(core::http::serveHttpConnection(
                server->_loop, std::move(socket), &server->_handler, core::http::HttpServerOptions {}));
        }
    }

    core::net::EventLoop* _loop;
    Handler _handler;
    ServerMode _mode;
    std::shared_ptr<core::net::ITlsContext> _tls;
    std::unique_ptr<core::net::IListener> _listener;
    std::vector<std::unique_ptr<core::net::ISocket>> _held;
    uint16_t _port = 0;
};

/// The policy of @p connects (Connect rows) and @p lookups; each must parse.
[[nodiscard]] inline policy::NetworkPolicy policyOf(std::vector<std::string_view> const& connects,
                                                    std::vector<std::string_view> const& lookups = { "*" })
{
    auto rules = std::vector<policy::NetworkRule> {};
    for (auto const text: connects)
    {
        auto rule = policy::parseNetworkRule(policy::NetworkOperation::Connect, text);
        REQUIRE(rule.has_value());
        rules.push_back(*rule);
    }
    auto names = std::vector<policy::LookupRule> {};
    for (auto const text: lookups)
    {
        auto rule = policy::parseLookupRule(text);
        REQUIRE(rule.has_value());
        names.push_back(*rule);
    }
    return policy::NetworkPolicy { std::move(rules), std::move(names) };
}

/// A response the client returned, read to its end.
struct Answer
{
    StatusCode status = 0; ///< The status.
    FieldsData headers {}; ///< The headers.
    std::string body {};   ///< The body.
};

/// The client's world: the loop, the network seams, and a store whose WasiHost has the wasi:http host.
class ClientWorld
{
  public:
    /// The world's names: `localhost` and `a.test` are loopback, `far.test` is 10.0.0.1.
    [[nodiscard]] static std::map<std::string, std::vector<core::net::IpSocketAddress>> defaultNames()
    {
        return { { "localhost", { v4(127, 0, 0, 1) } },
                 { "a.test", { v4(127, 0, 0, 1) } },
                 { "far.test", { v4(10, 0, 0, 1) } },
                 { "far.test.", { v4(10, 0, 0, 1) } } };
    }

    /// @param policy The WasiHost's network policy: by default, connects to 127.0.0.0/8 and every lookup.
    /// @param tls The client TLS context; none: `https` is `configuration-error`.
    /// @param options The client's pool and default deadlines.
    explicit ClientWorld(policy::NetworkPolicy policy = policyOf({ "127.0.0.0/8:*" }),
                         core::net::ITlsContext* tls = nullptr,
                         core::http::HttpClientOptions options = {}):
        names { defaultNames() },
        _resolver { policy::makePolicedResolver(names, policy, _gate) },
        _system { core::net::makeConnector(loop, _literals) },
        dialler { *_system },
        _connector { policy::makePolicedConnector(dialler, *_resolver, loop, std::move(policy)) }
    {
        fixture.useLoop(loop);
        fixture.useResolver(*_resolver);
        _host.emplace(fixture.services(), WasiLimits {});
        _http.emplace(*_host, WasiHttpServices { .connector = *_connector, .tls = tls, .client = options });
        _types.emplace(*_host, WasiHttpServices { .connector = *_connector });
        auto const component = _harness.load(isoline::wasi::testing::componentBytes(HttpTypesGuest));
        REQUIRE(_http->define(_linker).has_value());
        auto context =
            fixture.run(WasiContext::create(fixture.services(), Grants {}, WasiLimits {}, nullptr));
        REQUIRE(context.has_value());
        _store = std::make_unique<component::api::ComponentStore>(
            _harness.engine, _harness.allocator, component::api::ComponentConfig {}, std::move(*context));
        _instance.emplace(component::api::testing::instanceOf(_store->instantiate(component, _linker)));
        _context.emplace(*_store);
    }

    ClientWorld(ClientWorld const&) = delete;
    ClientWorld& operator=(ClientWorld const&) = delete;
    ClientWorld(ClientWorld&&) = delete;
    ClientWorld& operator=(ClientWorld&&) = delete;

    /// Ends the store before the loop its connections are registered with.
    ~ClientWorld()
    {
        _context.reset();
        _instance.reset();
        _store.reset();
    }

    /// A call of the store.
    [[nodiscard]] typed::HostCall call() noexcept { return typed::HostCall { *_context }; }

    /// A bodiless request of @p line with @p headers and @p options, adopted by the store.
    [[nodiscard]] typed::Own<generated::http::types::IRequest> request(
        RequestLine line,
        std::shared_ptr<FieldsData> headers = std::make_shared<FieldsData>(),
        std::shared_ptr<OptionsData> options = nullptr)
    {
        auto own = call().adopt<generated::http::types::IRequest>(
            _host->resourceTypes().httpTypesRequest,
            std::make_unique<HostRequest>(std::move(line),
                                          std::move(headers),
                                          std::move(options),
                                          ConsumedBody {},
                                          _types->environment(),
                                          HostBytesCharge {}));
        REQUIRE(own.has_value());
        return std::move(*own);
    }

    /// A GET of `http://<authority><path>`.
    [[nodiscard]] typed::Own<generated::http::types::IRequest> get(std::string authority,
                                                                   std::optional<std::string> path = "/")
    {
        return request(RequestLine { .pathWithQuery = std::move(path),
                                     .scheme = Scheme { std::in_place_index<0> },
                                     .authority = std::move(authority) });
    }

    /// Sends @p request through the client, the loop turned until it answers (bounded).
    [[nodiscard]] std::expected<typed::Own<generated::http::types::IResponse>, ErrorCode> send(
        typed::Own<generated::http::types::IRequest> request)
    {
        auto result = std::optional<
            typed::HostResult<std::expected<typed::Own<generated::http::types::IResponse>, ErrorCode>>> {};
        auto const run = [](HostClient* client,
                            typed::HostCall call,
                            typed::Own<generated::http::types::IRequest> own,
                            decltype(result)* out) -> core::async::Task<void> {
            *out = co_await client->send(call, std::move(own));
        };
        auto const finished = core::net::testing::blockOnWithin(
            loop, run(&_http->client(), call(), std::move(request), &result), ClientDeadline);
        REQUIRE(finished);
        REQUIRE(result.has_value());
        REQUIRE(result->has_value());
        return std::move(**result);
    }

    /// The response @p own names, read to its end (bounded).
    [[nodiscard]] Answer read(typed::Own<generated::http::types::IResponse>& own)
    {
        auto released = call().release(_host->resourceTypes().httpTypesResponse, own);
        REQUIRE(released.has_value());
        auto& response = dynamic_cast<HostResponse&>(**released);
        auto const& headers = *response.headers();
        auto answer = Answer { .status = response.status(),
                               .headers = FieldsData { .entries = headers.entries, .bytes = headers.bytes } };
        auto body = response.takeBody();
        auto* const incoming = std::get_if<IncomingBody>(&body);
        REQUIRE(incoming != nullptr);
        auto const drain = [](core::http::IBodyReader* reader, std::string* out) -> core::async::Task<void> {
            while (true)
            {
                auto chunk = co_await reader->read(4096);
                if (!chunk)
                    co_return;
                for (auto const byte: chunk->bytes)
                    out->push_back(static_cast<char>(byte));
                if (chunk->end == core::http::BodyEnd::Reached)
                    co_return;
            }
        };
        REQUIRE(core::net::testing::blockOnWithin(
            loop, drain(incoming->reader.get(), &answer.body), ClientDeadline));
        return answer;
    }

    /// The label of @p error's case.
    [[nodiscard]] static std::string_view labelOf(ErrorCode const& error)
    {
        return std::visit([](auto const& alternative) { return std::decay_t<decltype(alternative)>::Label; },
                          error);
    }

    /// The label of the error @p answer failed with (REQUIREd to have failed).
    template <typename T>
    [[nodiscard]] static std::string_view caseOf(std::expected<T, ErrorCode> const& answer)
    {
        REQUIRE_FALSE(answer.has_value());
        return labelOf(answer.error());
    }

    /// The client.
    [[nodiscard]] HostClient& client() noexcept { return _http->client(); }

    /// The WasiHost.
    [[nodiscard]] WasiHost const& host() const noexcept { return *_host; }

    /// The wasi:http host.
    [[nodiscard]] WasiHttp const& http() const noexcept { return *_http; }

    core::net::PlatformLoop loop {};                ///< The real loop.
    isoline::wasi::testing::WasiFixture fixture {}; ///< The services, over the loop.
    NameTable names;                                ///< What names resolve to.

  private:
    policy::LookupGate _gate { 4 };
    std::unique_ptr<core::net::IAsyncAddressResolver> _resolver;
    core::net::InlineAddressResolver _literals {};
    std::unique_ptr<core::net::IConnector> _system;

  public:
    CountingConnector dialler; ///< What the policed connector dials through.

  private:
    std::unique_ptr<core::net::IConnector> _connector;
    component::api::testing::ApiHarness _harness {};
    std::optional<WasiHost> _host {};
    std::optional<WasiHttp> _http {};
    std::optional<HostHttpTypes> _types {};
    component::api::Linker _linker { component::api::ComponentConfig {} };
    std::unique_ptr<component::api::ComponentStore> _store;
    std::optional<component::api::ComponentInstance> _instance;
    std::optional<component::api::HostComponentContext> _context;
};

} // namespace isoline::wasi::http::testing
