// SPDX-License-Identifier: Apache-2.0
// wasi:http/client#send over TLS (P14b Task 13, D1, D8), a TLS build's cases (label tls): loopback servers
// with certificates generated here, a client trusting exactly what the case says, and TLS that fails closed:
// a wrong name, a wrong IP SAN, an untrusted certificate and a server's alert each refuse the request before
// one byte of it reaches the server.

#include <core/async/Task.hpp>
#include <core/net/IListener.hpp>
#include <core/net/Sockets.hpp>
#include <core/net/Tls.hpp>
#include <core/net/testing/StrictTlsPeer.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/testing/Environment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <isoline/wasi/http/HostClient.hpp>
#include <isoline/wasi/http/testing/ClientWorld.hpp>

using namespace isoline::wasi::http;
using isoline::wasi::http::testing::ClientWorld;
using isoline::wasi::http::testing::Reply;
using isoline::wasi::http::testing::ServerMode;
using isoline::wasi::http::testing::TestServer;

namespace
{

/// A certificate and key, self-signed, for @p names.
[[nodiscard]] core::net::CertKeyPem certificateFor(std::vector<std::string> names)
{
    auto material = core::net::generateSelfSignedCertificate(
        core::net::SelfSignedOptions { .commonName = names.front(), .subjectNames = std::move(names) });
    REQUIRE(material.has_value());
    return std::move(*material);
}

/// A server context presenting @p material.
[[nodiscard]] std::shared_ptr<core::net::ITlsContext> serverContext(core::net::CertKeyPem const& material)
{
    auto context = core::net::makeTlsServerContext(
        material.certPem, material.keyPem, core::net::TlsOptions { .alpn = { "http/1.1" } });
    REQUIRE(context.has_value());
    return std::move(*context);
}

/// What building a client context reads through: @p files, and @p loop as both executors.
struct TlsReading
{
    explicit TlsReading(core::platform::testing::InMemoryFileSystem files): files { std::move(files) } {}

    /// Builds the client context of @p settings on @p loop.
    [[nodiscard]] std::expected<std::shared_ptr<core::net::ITlsContext>, std::string> build(
        core::net::EventLoop& loop, TlsSettings settings) const
    {
        return loop.blockOn(makeClientTls(
            std::move(settings),
            TlsServices { .files = files, .environment = environment, .home = loop, .blocking = loop }));
    }

    core::platform::testing::InMemoryFileSystem files;
    core::testing::FakeEnvironment environment {};
};

/// A client context trusting exactly the certificates of @p trusted (PemFile, D8), built on @p loop.
[[nodiscard]] std::shared_ptr<core::net::ITlsContext> trusting(
    core::net::EventLoop& loop, std::vector<core::net::CertKeyPem const*> const& trusted)
{
    auto pem = std::string {};
    for (auto const* material: trusted)
        pem += material->certPem;
    auto reading = TlsReading { core::platform::testing::InMemoryFileSystem {
        core::platform::testing::FileEntry { .path = "/trust.pem", .content = pem } } };
    auto context =
        reading.build(loop, TlsSettings { .trust = TrustSource::PemFile, .pemFile = "/trust.pem" });
    REQUIRE(context.has_value());
    REQUIRE(*context != nullptr);
    return std::move(*context);
}

/// An https GET of @p authority's `/`.
[[nodiscard]] RequestLine httpsGet(std::string authority)
{
    return RequestLine { .pathWithQuery = "/",
                         .scheme = Scheme { std::in_place_index<1> },
                         .authority = std::move(authority) };
}

/// A TLS client world over @p tls: connects to loopback, every lookup.
struct TlsWorld
{
    explicit TlsWorld(std::vector<core::net::CertKeyPem const*> const& trusted):
        context { trusting(bootstrap, trusted) },
        world { testing::policyOf({ "127.0.0.0/8:*" }), context.get() }
    {
    }

    core::net::PlatformLoop bootstrap {}; ///< Where the context was built.
    std::shared_ptr<core::net::ITlsContext> context;
    ClientWorld world;
};

/// A server that answers every ClientHello with the fatal alert @p alert, through OpenSSL alone.
class AlertServer
{
  public:
    AlertServer(core::net::EventLoop& loop, core::net::CertKeyPem material, uint8_t alert):
        _material { std::move(material) }, _alert { alert }
    {
        auto listener = core::net::listen(loop, "127.0.0.1", 0);
        REQUIRE(listener.has_value());
        _listener = std::move(*listener);
        auto const address = core::net::toIpSocketAddress(*_listener->localEndpoint());
        REQUIRE(address.has_value());
        port = address->port;
        loop.spawn(serve(this));
    }

    ~AlertServer() { _listener->close(); }
    AlertServer(AlertServer const&) = delete;
    AlertServer& operator=(AlertServer const&) = delete;
    AlertServer(AlertServer&&) = delete;
    AlertServer& operator=(AlertServer&&) = delete;

    uint16_t port = 0; ///< Where it listens.

  private:
    [[nodiscard]] static core::async::Task<void> serve(AlertServer* server)
    {
        auto accepted = co_await server->_listener->accept();
        if (!accepted)
            co_return;
        auto peer = core::net::testing::StrictTlsPeer::server(
            server->_material,
            core::net::testing::StrictTlsPeerOptions { .refuseWithAlert = server->_alert });
        if (!peer)
            co_return;
        server->_socket = std::move(*accepted);
        std::ignore = co_await (*peer)->handshake(server->_socket.get());
    }

    core::net::CertKeyPem _material;
    uint8_t _alert;
    std::unique_ptr<core::net::IListener> _listener;
    std::unique_ptr<core::net::ISocket> _socket;
};

} // namespace

TEST_CASE("Tls.verifiesHostName", "[tls]")
{
    auto const localhost = certificateFor({ "localhost" });
    auto const other = certificateFor({ "other.test" });
    auto tls = TlsWorld { { &localhost, &other } };
    auto& world = tls.world;
    auto good =
        TestServer { world.loop, Reply { .body = "secret" }, ServerMode::Answers, serverContext(localhost) };
    auto response = world.send(world.request(httpsGet("localhost:" + std::to_string(good.port()))));
    REQUIRE(response.has_value());
    CHECK(world.read(*response).body == "secret");
    // A trusted certificate for another name: refused, and the server read no request.
    auto wrong = TestServer { world.loop, Reply {}, ServerMode::Answers, serverContext(other) };
    auto refused = world.send(world.request(httpsGet("localhost:" + std::to_string(wrong.port()))));
    CHECK(ClientWorld::caseOf(refused) == "TLS-certificate-error");
    CHECK(wrong.seen.empty());
}

TEST_CASE("Tls.ipLiteralAuthority", "[tls]")
{
    auto const literal = certificateFor({ "127.0.0.1" });
    auto const named = certificateFor({ "localhost" });
    auto tls = TlsWorld { { &literal, &named } };
    auto& world = tls.world;
    auto server =
        TestServer { world.loop, Reply { .body = "ip" }, ServerMode::Answers, serverContext(literal) };
    auto response = world.send(world.request(httpsGet("127.0.0.1:" + std::to_string(server.port()))));
    REQUIRE(response.has_value());
    CHECK(world.read(*response).body == "ip");
    // A certificate naming the host by DNS only does not cover its address.
    auto dnsOnly = TestServer { world.loop, Reply {}, ServerMode::Answers, serverContext(named) };
    auto refused = world.send(world.request(httpsGet("127.0.0.1:" + std::to_string(dnsOnly.port()))));
    CHECK(ClientWorld::caseOf(refused) == "TLS-certificate-error");
    CHECK(dnsOnly.seen.empty());
}

TEST_CASE("Tls.alertPayload", "[tls]")
{
    auto const localhost = certificateFor({ "localhost" });
    auto tls = TlsWorld { { &localhost } };
    auto& world = tls.world;
    constexpr auto HandshakeFailure = uint8_t { 40 };
    auto server = AlertServer { world.loop, localhost, HandshakeFailure };
    auto refused = world.send(world.request(httpsGet("localhost:" + std::to_string(server.port))));
    REQUIRE(ClientWorld::caseOf(refused) == "TLS-alert-received");
    auto const& payload = std::get<caseIndexOf<ErrorCode>("TLS-alert-received")>(refused.error()).value;
    CHECK(payload.alertId == HandshakeFailure);
}

TEST_CASE("Tls.selfSignedRefused", "[tls]")
{
    auto const trusted = certificateFor({ "localhost" });
    auto const stranger = certificateFor({ "localhost" });
    auto tls = TlsWorld { { &trusted } };
    auto& world = tls.world;
    auto server = TestServer { world.loop, Reply {}, ServerMode::Answers, serverContext(stranger) };
    auto refused = world.send(world.request(httpsGet("localhost:" + std::to_string(server.port()))));
    CHECK(ClientWorld::caseOf(refused) == "TLS-certificate-error");
    CHECK(server.seen.empty());
}

TEST_CASE("Tls.noTrustFailsClosed", "[tls]")
{
    auto loop = core::net::PlatformLoop {};
    auto reading = TlsReading { core::platform::testing::InMemoryFileSystem {
        core::platform::testing::FileEntry { .path = "/empty.pem", .content = "" },
        core::platform::testing::FileEntry { .path = "/junk.pem",
                                             .content = "-----BEGIN CERTIFICATE-----\nnot\n" } } };
    for (auto const* const file: { "/missing.pem", "/empty.pem", "/junk.pem" })
    {
        auto const context =
            reading.build(loop, TlsSettings { .trust = TrustSource::PemFile, .pemFile = file });
        REQUIRE_FALSE(context.has_value());
        CHECK(context.error().find(file) != std::string::npos);
    }
}
