// SPDX-License-Identifier: Apache-2.0
#pragma once
// The wasi:http service's test world (P14b Task 14): a service component loaded once, a fresh store per
// request (StoreFactory), the ComponentHttpHandler serving it on a loopback port the test owns, and a client
// that reads each answer to its end, every wait bounded. The WasiHost's client dials through the policed
// connector, as ClientWorld's does, for a middleware's forwarding.

#include <core/async/Task.hpp>
#include <core/http/Body.hpp>
#include <core/http/HttpClient.hpp>
#include <core/http/HttpServer.hpp>
#include <core/http/Message.hpp>
#include <core/net/IListener.hpp>
#include <core/net/PlatformLoop.hpp>
#include <core/net/Sockets.hpp>
#include <core/net/testing/CoroTestSupport.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/wasi/CallRecorder.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/http/HostService.hpp>
#include <isoline/wasi/http/WasiHttp.hpp>
#include <isoline/wasi/http/testing/ClientWorld.hpp>
#include <isoline/wasi/policy/PolicedConnector.hpp>
#include <isoline/wasi/policy/PolicedResolver.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

namespace isoline::wasi::http::testing
{

/// The pinned wasi-testsuite's guest @p name (`http-service`, …): its bytes, or none when the suite was not
/// fetched into the build tree (target wasi-testsuite-fetch).
[[nodiscard]] inline std::optional<std::vector<std::byte>> suiteGuest(std::string_view name)
{
    auto const path =
        std::filesystem::path { ISOLINE_WASI_TESTSUITE_DIR } / "prebuilt" / (std::string { name } + ".wasm");
    auto file = std::ifstream { path, std::ios::binary };
    if (!file)
        return std::nullopt;
    // Through rdbuf(): slurped through an istreambuf_iterator instead, GCC 14's release build reports a
    // potential null dereference of the stream buffer (as ReadmeExample_test.cpp's linesOfFile() notes).
    auto buffer = std::ostringstream {};
    buffer << file.rdbuf();
    auto const text = std::move(buffer).str();
    auto bytes = std::vector<std::byte> {};
    bytes.reserve(text.size());
    for (auto const character: text)
        bytes.push_back(static_cast<std::byte>(character));
    return bytes;
}

/// A request body over a string, read a chunk at a time.
class TextBodyReader final: public core::http::IBodyReader
{
  public:
    explicit TextBodyReader(std::string text): _text { std::move(text) } {}

    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::BodyChunk>> read(
        std::size_t maxBytes) override
    {
        auto const count = std::min(maxBytes, _text.size() - _at);
        auto chunk = core::http::BodyChunk {};
        for (auto const character: std::string_view { _text }.substr(_at, count))
            chunk.bytes.push_back(static_cast<std::byte>(character));
        _at += count;
        chunk.end = _at == _text.size() ? core::http::BodyEnd::Reached : core::http::BodyEnd::More;
        co_return chunk;
    }

    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::Fields>> trailers() override
    {
        co_return core::http::Fields {};
    }

  private:
    std::string _text;
    std::size_t _at = 0;
};

/// Makes a store of one component per request over one linker, as `serve` does (D9).
class StoreFactory final: public IRequestStoreFactory
{
  public:
    /// @param harness Its engine and allocator (outlives it).
    /// @param component The component (outlives it).
    /// @param linker The linker WASI and wasi:http are defined on (outlives it).
    /// @param services The services of each store's WasiContext.
    StoreFactory(component::api::testing::ApiHarness& harness,
                 component::api::Component const& component,
                 component::api::Linker const& linker,
                 WasiServices services):
        _harness { &harness }, _component { &component }, _linker { &linker }, _services { services }
    {
    }

    [[nodiscard]] core::async::Task<std::expected<RequestStore, StoreRefusal>> create() override
    {
        if (refusal)
            co_return std::unexpected { *refusal };
        auto context = co_await WasiContext::create(_services, Grants {}, limits, nullptr);
        if (!context)
            co_return std::unexpected { StoreRefusal { .reason = "no WASI context" } };
        streamBytes = (*context)->streamBytes();
        auto store = std::make_unique<component::api::ComponentStore>(
            _harness->engine, _harness->allocator, component::api::ComponentConfig {}, std::move(*context));
        auto instance = store->instantiate(*_component, *_linker);
        if (!instance)
            co_return std::unexpected { StoreRefusal { .reason = "not instantiated" } };
        ++created;
        interrupter = store->interrupter();
        co_return RequestStore { .lease = lease,
                                 .store = std::move(store),
                                 .instance = std::move(*instance) };
    }

    std::size_t created = 0;                                   ///< The stores it made.
    std::optional<StoreRefusal> refusal {};                    ///< When set, every store is refused so.
    WasiLimits limits {};                                      ///< Of every store it makes.
    std::shared_ptr<IRequestLease> lease {};                   ///< Tied to every store it makes.
    std::shared_ptr<isoline::api::Interrupter> interrupter {}; ///< The last store's.
    std::shared_ptr<HostByteBudget> streamBytes {};            ///< The last store's.

  private:
    component::api::testing::ApiHarness* _harness;
    component::api::Component const* _component;
    component::api::Linker const* _linker;
    WasiServices _services;
};

/// An answer the test's client read to its end.
struct Served
{
    uint16_t status = 0;                               ///< The status.
    core::http::Fields fields {};                      ///< The head's fields.
    std::string body {};                               ///< The body, as far as it came.
    std::optional<core::http::HttpError> bodyError {}; ///< What ended the body early, if anything did.
};

/// A request of the test's client.
struct Asked
{
    std::string method = "GET";                                 ///< The method.
    std::string target = "/";                                   ///< The request target.
    std::optional<std::string> body {};                         ///< The body, sent with its length.
    std::vector<std::pair<std::string, std::string>> fields {}; ///< The head's fields.
    std::function<void()> onChunk {}; ///< Called as handle() has each chunk of the answer's body; none: not.
};

/// The service's world: a loop, the services over it, the WasiHost with wasi:http, a service component
/// served on a loopback port, and a client.
class ServiceWorld
{
  public:
    /// @param guest The service component's bytes.
    /// @param policy The WasiHost's network policy (a middleware's forwarding): connects to 127.0.0.0/8.
    explicit ServiceWorld(std::span<std::byte const> guest,
                          policy::NetworkPolicy policy = policyOf({ "127.0.0.0/8:*" }),
                          ServiceOptions options = {}):
        _resolver { policy::makePolicedResolver(_names, policy, _gate) },
        _system { core::net::makeConnector(loop, _literals) },
        _connector { policy::makePolicedConnector(*_system, *_resolver, loop, std::move(policy)) },
        _client { loop, *_system, nullptr, core::http::HttpClientOptions {} }
    {
        namespace fixtures = isoline::component::runtime::testing;
        fixture.useLoop(loop);
        fixture.useResolver(*_resolver);
        _host.emplace(fixture.services(&log), WasiLimits {});
        _http.emplace(*_host, WasiHttpServices { .connector = *_connector });
        REQUIRE(_host->define(_linker).has_value());
        REQUIRE(_http->define(_linker).has_value());
        REQUIRE(_http->defineForwardingHandler(_linker).has_value());
        _component.emplace(_harness.load(
            guest,
            component::api::ComponentConfig {
                .features = fixtures::asyncOptions(isoline::api::ExecutionEngine::Reference)
                                .features.with(isoline::component::ComponentFeature::MoreAsyncBuiltins) }));
        _stores.emplace(_harness, *_component, _linker, fixture.services(&log));
        _handler.emplace(*_http, *_stores, options);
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

    ServiceWorld(ServiceWorld const&) = delete;
    ServiceWorld& operator=(ServiceWorld const&) = delete;
    ServiceWorld(ServiceWorld&&) = delete;
    ServiceWorld& operator=(ServiceWorld&&) = delete;

    ~ServiceWorld()
    {
        _listener->close();
        std::ignore = loop.runOnce(std::chrono::milliseconds { 0 });
    }

    /// The port the service listens on.
    [[nodiscard]] uint16_t port() const noexcept { return _port; }

    /// Sends @p asked to the service over the loopback, and reads the answer to its end (bounded).
    [[nodiscard]] Served ask(Asked asked)
    {
        auto served = std::optional<Served> {};
        auto const run =
            [](ServiceWorld* world, Asked request, std::optional<Served>* out) -> core::async::Task<void> {
            auto outgoing = core::http::OutgoingRequest {};
            outgoing.origin = core::http::Origin { .scheme = core::http::Scheme::Http,
                                                   .host = "127.0.0.1",
                                                   .port = world->_port };
            auto method = core::http::Method::parse(request.method);
            auto target = core::http::RequestTarget::parse(request.target);
            if (!method || !target)
                co_return;
            outgoing.head.method = std::move(*method);
            outgoing.head.target = std::move(*target);
            for (auto const& [name, value]: request.fields)
                std::ignore = outgoing.head.fields.append(name, value);
            if (request.body)
                outgoing.body = std::make_unique<core::http::BufferBodySource>(std::move(*request.body));
            auto response = co_await world->_client.send(std::move(outgoing));
            if (!response)
                co_return;
            auto answer = Served { .status = response->head.status, .fields = response->head.fields };
            co_await readBody(response->body.get(), &answer);
            *out = std::move(answer);
        };
        auto task = run(this, std::move(asked), &served);
        auto const finished = core::net::testing::blockOnWithin(loop, std::move(task), ClientDeadline);
        REQUIRE(finished);
        REQUIRE(served.has_value());
        return std::move(*served);
    }

    /// Hands the handler @p asked in-process, its `Host` field @p authority, and reads the answer to its end
    /// (bounded).
    [[nodiscard]] Served handle(Asked asked, std::string const& authority)
    {
        auto served = std::optional<Served> {};
        auto const run = [](ComponentHttpHandler* handler,
                            Asked request,
                            std::string host,
                            std::optional<Served>* out) -> core::async::Task<void> {
            auto incoming = core::http::IncomingRequest {};
            auto method = core::http::Method::parse(request.method);
            auto target = core::http::RequestTarget::parse(request.target);
            if (!method || !target)
                co_return;
            incoming.head.method = std::move(*method);
            incoming.head.target = std::move(*target);
            std::ignore = incoming.head.fields.append("host", host);
            incoming.body = std::make_unique<TextBodyReader>(request.body.value_or(""));
            auto response = co_await handler->handle(std::move(incoming));
            if (!response)
                co_return;
            auto answer = Served { .status = response->head.status, .fields = response->head.fields };
            if (response->body)
                co_await readSource(response->body.get(), &answer, request.onChunk);
            *out = std::move(answer);
        };
        auto task = run(&*_handler, std::move(asked), authority, &served);
        auto const finished = core::net::testing::blockOnWithin(loop, std::move(task), ClientDeadline);
        REQUIRE(finished);
        REQUIRE(served.has_value());
        return std::move(*served);
    }

    /// The stores made so far.
    [[nodiscard]] std::size_t storesMade() const noexcept { return _stores->created; }

    /// The store factory.
    [[nodiscard]] StoreFactory& stores() noexcept { return *_stores; }

    /// The handler.
    [[nodiscard]] ComponentHttpHandler& handler() noexcept { return *_handler; }

    core::net::PlatformLoop loop {};                ///< The real loop.
    isoline::wasi::testing::WasiFixture fixture {}; ///< The services, over the loop.
    CallLog log {};                                 ///< Every bound function reached.

  private:
    /// Reads @p reader to its end into @p answer, or until it fails.
    [[nodiscard]] static core::async::Task<void> readBody(core::http::IBodyReader* reader, Served* answer)
    {
        while (true)
        {
            auto chunk = co_await reader->read(std::size_t { 16 } * 1024);
            if (!chunk)
            {
                answer->bodyError = std::move(chunk.error());
                co_return;
            }
            for (auto const byte: chunk->bytes)
                answer->body.push_back(static_cast<char>(byte));
            if (chunk->end == core::http::BodyEnd::Reached)
                co_return;
        }
    }

    /// Reads @p source to its end into @p answer, or until it fails, calling @p onChunk at each chunk.
    [[nodiscard]] static core::async::Task<void> readSource(core::http::IBodySource* source,
                                                            Served* answer,
                                                            std::function<void()> onChunk)
    {
        while (true)
        {
            auto chunk = co_await source->next();
            if (!chunk)
            {
                answer->bodyError = std::move(chunk.error());
                co_return;
            }
            for (auto const byte: chunk->bytes)
                answer->body.push_back(static_cast<char>(byte));
            if (onChunk)
                onChunk();
            if (chunk->end == core::http::BodyEnd::Reached)
                co_return;
        }
    }

    /// Serves every connection until the listener closes.
    [[nodiscard]] static core::async::Task<void> acceptLoop(ServiceWorld* world)
    {
        auto* const listener = world->_listener.get();
        while (true)
        {
            auto accepted = co_await listener->accept();
            if (!accepted)
                co_return;
            world->loop.spawn(core::http::serveHttpConnection(
                &world->loop, std::move(*accepted), &*world->_handler, core::http::HttpServerOptions {}));
        }
    }

    NameTable _names { ClientWorld::defaultNames() };
    policy::LookupGate _gate { 4 };
    std::unique_ptr<core::net::IAsyncAddressResolver> _resolver;
    core::net::InlineAddressResolver _literals {};
    std::unique_ptr<core::net::IConnector> _system;
    std::unique_ptr<core::net::IConnector> _connector;
    core::http::HttpClient _client;
    component::api::testing::ApiHarness _harness {};
    std::optional<WasiHost> _host {};
    std::optional<WasiHttp> _http {};
    component::api::Linker _linker { component::api::ComponentConfig {} };
    std::optional<component::api::Component> _component {};
    std::optional<StoreFactory> _stores {};
    std::optional<ComponentHttpHandler> _handler {};
    std::unique_ptr<core::net::IListener> _listener;
    uint16_t _port = 0;
};

} // namespace isoline::wasi::http::testing
