// SPDX-License-Identifier: Apache-2.0
// wasi:sockets' TCP lifecycle (P14b Task 7): bind, connect and listen through the policed factory, the state
// machine's invalid-state rows, the argument checks before any policy or OS call, the accept stream, and the
// shared ownership of the listener (WIT). Loopback only, every wait bounded.

#include <core/async/Task.hpp>
#include <core/net/IAsyncDatagramSocket.hpp>
#include <core/net/ITcpSocket.hpp>
#include <core/net/IpSocketAddress.hpp>
#include <core/net/NetError.hpp>
#include <core/net/SocketAddress.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/wasi/generated/BoundFunctions.hpp>
#include <isoline/wasi/policy/PolicedSocketFactory.hpp>
#include <isoline/wasi/sockets/ContextQuota.hpp>
#include <isoline/wasi/sockets/ErrorMapping.hpp>
#include <isoline/wasi/sockets/HostTcpSocket.hpp>
#include <isoline/wasi/sockets/TcpStates.hpp>
#include <isoline/wasi/testing/SocketWorld.hpp>

#ifndef _WIN32
    #include <sys/socket.h>

    #include <unistd.h>

    #include <netinet/in.h>
#endif

using namespace isoline::wasi;
using core::net::AddressFamily;
using isoline::wasi::sockets::SocketError;
using isoline::wasi::sockets::TcpState;
using isoline::wasi::testing::caseOf;
using isoline::wasi::testing::policyOf;
using isoline::wasi::testing::portOf;
using isoline::wasi::testing::SocketWorld;
using isoline::wasi::testing::witV4;
using isoline::wasi::testing::witV6;
using policy::NetworkOperation;
using namespace std::chrono_literals;

namespace
{

/// A core-cpp listener on 127.0.0.1 at a free port, outside the guest's policy: the peer a test connects to.
struct Server
{
    explicit Server(core::net::EventLoop& loop)
    {
        auto socket = core::net::openTcpSocket(loop, AddressFamily::Ipv4);
        REQUIRE(socket.has_value());
        REQUIRE((*socket)
                    ->bind(core::net::toEndpoint(core::net::IpSocketAddress {
                        .address = core::net::Ipv4Address { .octets = { 127, 0, 0, 1 } } }))
                    .has_value());
        auto listening = (*socket)->listen(16);
        REQUIRE(listening.has_value());
        listener = std::move(*listening);
        port = listener->boundPort();
    }

    std::unique_ptr<core::net::IListener> listener; ///< The listener.
    uint16_t port = 0;                              ///< Its port.
};

/// A port nothing listens on: bound once, then closed.
[[nodiscard]] uint16_t closedPort(core::net::EventLoop& loop)
{
    auto const server = Server { loop };
    return server.port;
}

/// The local port of @p socket (REQUIREd to have one).
[[nodiscard]] uint16_t localPortOf(SocketWorld& world, sockets::HostTcpSocket& socket)
{
    auto call = world.call();
    auto const local = socket.getLocalAddress(call);
    REQUIRE(local.has_value());
    REQUIRE(local->has_value());
    return portOf(**local);
}

/// Binds @p socket to 127.0.0.1:0 (REQUIREd).
void bindLoopback(SocketWorld& world, sockets::HostTcpSocket& socket)
{
    auto call = world.call();
    auto const bound = socket.bind(call, witV4(127, 0, 0, 1, 0));
    REQUIRE(bound.has_value());
    REQUIRE(bound->has_value());
}

} // namespace

TEST_CASE("Tcp.bindConnectListenAccept")
{
    auto world = SocketWorld {};
    auto& listening = world.give(0);
    bindLoopback(world, listening);
    REQUIRE(world.await("listen", { 0 }) == 0);
    CHECK(listening.state() == TcpState::Listening);
    auto call = world.call();
    CHECK(*listening.getIsListening(call));
    auto const port = localPortOf(world, listening);
    CHECK(port != 0);
    CHECK(world.await("local-port", { 0 }) == port);

    auto client = world.tcp();
    REQUIRE(world.connect(*client, witV4(127, 0, 0, 1, port)).has_value());
    CHECK(client->state() == TcpState::Connected);
    CHECK_FALSE(*client->getIsListening(call));
    auto const remote = client->getRemoteAddress(call);
    REQUIRE(remote.has_value());
    REQUIRE(remote->has_value());
    CHECK(portOf(**remote) == port);

    // The accept stream yields one tcp-socket: connected, its peer the client.
    CHECK(world.await("accept", { 1 }) >> 4U == 1);
    CHECK(world.await("remote-port", { 1 }) == localPortOf(world, *client));
    CHECK(world.await("local-port", { 1 }) == port);
}

TEST_CASE("Tcp.transitionRows")
{
    auto world = SocketWorld {};
    auto server = Server { world.loop };

    SECTION("connect twice, listen and backlog after connect")
    {
        auto socket = world.tcp();
        REQUIRE(world.connect(*socket, witV4(127, 0, 0, 1, server.port)).has_value());
        CHECK(caseOf(world.connect(*socket, witV4(127, 0, 0, 1, server.port))) == "invalid-state");
        auto call = world.call();
        CHECK(caseOf(*socket->listen(call)) == "invalid-state");
        CHECK(caseOf(*socket->setListenBacklogSize(call, 10)) == "invalid-state");
        CHECK(caseOf(*socket->bind(call, witV4(127, 0, 0, 1, 0))) == "invalid-state");
    }
    SECTION("bind twice, connect after listen")
    {
        auto socket = world.tcp();
        bindLoopback(world, *socket);
        auto call = world.call();
        CHECK(caseOf(*socket->bind(call, witV4(127, 0, 0, 1, 0))) == "invalid-state");
        REQUIRE(socket->listen(call)->has_value());
        CHECK(caseOf(*socket->listen(call)) == "invalid-state");
        CHECK(caseOf(world.connect(*socket, witV4(127, 0, 0, 1, server.port))) == "invalid-state");
        CHECK(caseOf(*socket->getRemoteAddress(call)) == "invalid-state");
    }
    SECTION("an unbound socket has no addresses")
    {
        auto socket = world.tcp();
        auto call = world.call();
        CHECK(caseOf(*socket->getLocalAddress(call)) == "invalid-state");
        CHECK(caseOf(*socket->getRemoteAddress(call)) == "invalid-state");
        CHECK_FALSE(*socket->getIsListening(call));
    }
}

TEST_CASE("Tcp.invalidArguments")
{
    auto world = SocketWorld { policy::NetworkPolicy::allowAll() };
    auto const mapped = std::array<uint16_t, 8> { 0, 0, 0, 0, 0, 0xffff, 0x7f00, 0x0001 };
    auto v4 = world.tcp();
    auto v6 = world.tcp(AddressFamily::Ipv6);
    auto call = world.call();
    CHECK(caseOf(*v4->bind(call, witV6({ 0, 0, 0, 0, 0, 0, 0, 1 }, 0))) == "invalid-argument");
    CHECK(caseOf(*v4->bind(call, witV4(224, 0, 0, 1, 0))) == "invalid-argument");
    CHECK(caseOf(*v6->bind(call, witV6(mapped, 0))) == "invalid-argument");
    CHECK(caseOf(world.connect(*v6, witV6(mapped, 80))) == "invalid-argument");
    CHECK(caseOf(world.connect(*v4, witV4(127, 0, 0, 1, 0))) == "invalid-argument");
    CHECK(caseOf(world.connect(*v4, witV4(0, 0, 0, 0, 80))) == "invalid-argument");
    CHECK(caseOf(world.connect(*v4, witV4(255, 255, 255, 255, 80))) == "invalid-argument");
    CHECK(caseOf(world.connect(*v6, witV6({ 0, 0, 0, 0, 0, 0, 0, 0 }, 80))) == "invalid-argument");
    // Refused before the policy or the OS saw them, and the sockets are as they were.
    CHECK(world.spy.counts->binds == 0);
    CHECK(world.spy.counts->connects == 0);
    CHECK(v4->state() == TcpState::Unbound);
    CHECK(v6->state() == TcpState::Unbound);
}

TEST_CASE("Tcp.failedConnectCloses")
{
    SECTION("refused")
    {
        auto world = SocketWorld {};
        auto socket = world.tcp();
        CHECK(caseOf(world.connect(*socket, witV4(127, 0, 0, 1, closedPort(world.loop))))
              == "connection-refused");
        CHECK(socket->state() == TcpState::Closed);
        CHECK(caseOf(world.connect(*socket, witV4(127, 0, 0, 1, 80))) == "invalid-state");
        auto call = world.call();
        CHECK(caseOf(*socket->getLocalAddress(call)) == "invalid-state");
    }
    SECTION("denied")
    {
        auto world = SocketWorld { policyOf({ { NetworkOperation::Connect, "10.0.0.0/8:*" } }) };
        auto socket = world.tcp();
        CHECK(caseOf(world.connect(*socket, witV4(127, 0, 0, 1, 80))) == "access-denied");
        CHECK(socket->state() == TcpState::Closed);
        CHECK(caseOf(world.connect(*socket, witV4(10, 0, 0, 1, 80))) == "invalid-state");
    }
}

TEST_CASE("Tcp.unboundListenIsCheckedBind")
{
    // Listen rule alone: the implicit bind (the family's wildcard at port 0) has no Bind rule (D2).
    auto world = SocketWorld { policyOf({ { NetworkOperation::Listen, "127.0.0.1:8080" } }) };
    auto socket = world.tcp();
    auto call = world.call();
    CHECK(caseOf(*socket->listen(call)) == "access-denied");
    CHECK(socket->state() == TcpState::Unbound);
    CHECK_FALSE(*socket->getIsListening(call));
}

TEST_CASE("Tcp.remoteAfterResetIsInvalidState")
{
#ifdef _WIN32
    SKIP("the peer's reset is made with POSIX SO_LINGER; Windows' rows are native Windows CI's");
#else
    auto world = SocketWorld {};
    // A peer of plain POSIX sockets, so that it can close with SO_LINGER 0: a reset.
    auto const peer = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(peer >= 0);
    auto address = sockaddr_in {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    auto length = static_cast<socklen_t>(sizeof(address));
    REQUIRE(::bind(peer, reinterpret_cast<sockaddr const*>(&address), length) == 0);
    REQUIRE(::listen(peer, 1) == 0);
    REQUIRE(::getsockname(peer, reinterpret_cast<sockaddr*>(&address), &length) == 0);
    auto socket = world.tcp();
    REQUIRE(world.connect(*socket, witV4(127, 0, 0, 1, ntohs(address.sin_port))).has_value());
    auto const accepted = ::accept(peer, nullptr, nullptr);
    REQUIRE(accepted >= 0);
    auto const linger = ::linger { .l_onoff = 1, .l_linger = 0 };
    REQUIRE(::setsockopt(accepted, SOL_SOCKET, SO_LINGER, &linger, sizeof(linger)) == 0);
    ::close(accepted);
    ::close(peer);

    // The reset reaches the kernel's socket on its own; get-remote-address then answers ENOTCONN (Linux) or
    // EINVAL (macOS).
    auto call = world.call();
    auto remote = socket->getRemoteAddress(call);
    auto const deadline = std::chrono::steady_clock::now() + testing::LoopbackDeadline;
    while (remote->has_value() && std::chrono::steady_clock::now() < deadline)
    {
        world.turnFor(5ms);
        remote = socket->getRemoteAddress(call);
    }
    CHECK(caseOf(*remote) == "invalid-state");
#endif
}

TEST_CASE("Tcp.backlogRules")
{
    auto limits = WasiLimits {};
    limits.maxListenBacklog = 64;
    auto world = SocketWorld { testing::loopbackPolicy(), limits };
    auto socket = world.tcp();
    bindLoopback(world, *socket);
    auto call = world.call();
    CHECK(caseOf(*socket->setListenBacklogSize(call, 0)) == "invalid-argument");
    REQUIRE(socket->setListenBacklogSize(call, std::numeric_limits<uint32_t>::max())->has_value());
    REQUIRE(socket->listen(call)->has_value());
    CHECK(world.spy.counts->backlog == std::optional<uint32_t> { 64 });
    CHECK(caseOf(*socket->setListenBacklogSize(call, 10)) == "not-supported");
}

TEST_CASE("Tcp.socketCap")
{
    auto limits = WasiLimits {};
    limits.maxSockets = 4;
    auto world = SocketWorld { testing::loopbackPolicy(), limits };
    auto host = sockets::HostSockets { world.environment };
    auto call = world.call();
    for ([[maybe_unused]] auto const index: std::views::iota(0, 4))
    {
        auto const created = host.tcpSocketCreate(call, testing::socketTypes::IpAddressFamily::Ipv4);
        REQUIRE(created.has_value());
        REQUIRE(created->has_value());
    }
    CHECK(caseOf(*host.tcpSocketCreate(call, testing::socketTypes::IpAddressFamily::Ipv4))
          == "out-of-memory");
    CHECK(world.spy.opened == 4);
}

TEST_CASE("Tcp.socketCapHeldByStreams")
{
    // A socket's place in the quota is its OS object's: the accept and receive streams keep the listener and
    // the connection open after the guest dropped the handle, and keep the place with them.
    auto limits = WasiLimits {};
    limits.maxSockets = 4;
    auto world = SocketWorld { testing::loopbackPolicy(), limits };
    auto host = sockets::HostSockets { world.environment };
    auto server = testing::LoopbackServer { world.loop };
    auto call = world.call();
    auto* const context = &call.state<WasiContext>();
    auto accepts = std::vector<isoline::component::api::HostStream<
        isoline::component::api::typed::Own<testing::socketTypes::ITcpSocket>>> {};
    auto receives = std::vector<isoline::component::api::HostStream<uint8_t>> {};
    auto peers = std::vector<std::shared_ptr<core::net::ISocket>> {};
    auto refused = 0;
    for (auto const index: std::views::iota(0, 10))
    {
        auto place = sockets::enterQuota(world.environment.sockets, context, limits.maxSockets);
        if (place == nullptr)
        {
            ++refused;
            continue;
        }
        auto opened = world.spy.openTcp(AddressFamily::Ipv4);
        REQUIRE(opened.has_value());
        auto socket = std::make_unique<sockets::HostTcpSocket>(
            AddressFamily::Ipv4, std::move(*opened), world.environment, std::move(place));
        if (index % 2 == 0)
        {
            bindLoopback(world, *socket);
            auto stream = socket->listen(call);
            REQUIRE(stream.has_value());
            REQUIRE(stream->has_value());
            accepts.push_back(std::move(**stream));
        }
        else
        {
            REQUIRE(world.connect(*socket, witV4(127, 0, 0, 1, server.port)).has_value());
            peers.push_back(server.accept());
            auto streams = socket->receive(call);
            REQUIRE(streams.has_value());
            receives.push_back(std::move(std::get<0>(*streams)));
        }
        socket.reset(); // The guest drops the handle; its stream lives on.
    }
    CHECK(refused == 6);
    CHECK(caseOf(*host.tcpSocketCreate(call, testing::socketTypes::IpAddressFamily::Ipv4))
          == "out-of-memory");

    // The streams go: so do the OS objects, and their places.
    accepts.clear();
    receives.clear();
    auto isCreated = false;
    world.turnUntil([&] {
        auto const created = host.tcpSocketCreate(call, testing::socketTypes::IpAddressFamily::Ipv4);
        REQUIRE(created.has_value());
        isCreated = created->has_value();
        return isCreated;
    });
    CHECK(isCreated);
}

TEST_CASE("Tcp.deniedConnect")
{
    auto world = SocketWorld { policyOf({ { NetworkOperation::Connect, "127.0.0.2:*" } }) };
    auto server = Server { world.loop };
    auto socket = world.tcp();
    CHECK(caseOf(world.connect(*socket, witV4(127, 0, 0, 1, server.port))) == "access-denied");
    // No SYN: the listener accepts nothing within 200 ms.
    auto const accepted = std::make_shared<bool>(false);
    world.loop.spawn(
        [](core::net::IListener* listener, std::shared_ptr<bool> flag) -> core::async::Task<void> {
            auto const connection = co_await listener->accept();
            *flag = connection.has_value();
        }(server.listener.get(), accepted));
    world.turnFor(200ms);
    CHECK_FALSE(*accepted);
    server.listener->close();
    world.turnFor(10ms);
}

TEST_CASE("Tcp.listenStreamKeepsListener")
{
    auto world = SocketWorld {};
    auto& listening = world.give(0);
    bindLoopback(world, listening);
    REQUIRE(world.await("listen", { 0 }) == 0);
    auto const port = localPortOf(world, listening);
    // The guest drops the socket handle and keeps the accept stream: it still accepts.
    REQUIRE(world.await("drop-socket", { 0 }) == 0);
    auto client = world.tcp();
    REQUIRE(world.connect(*client, witV4(127, 0, 0, 1, port)).has_value());
    CHECK(world.await("accept", { 1 }) >> 4U == 1);
    CHECK(world.await("local-port", { 1 }) == port);
}

TEST_CASE("Tcp.listenerClosesAfterLastHandle")
{
    auto world = SocketWorld {};
    auto& listening = world.give(0);
    bindLoopback(world, listening);
    REQUIRE(world.await("listen", { 0 }) == 0);
    auto const port = localPortOf(world, listening);
    // The guest drops the stream and keeps the socket: the listener is still open.
    REQUIRE(world.await("drop-accepts") == 0);
    auto first = world.tcp();
    CHECK(world.connect(*first, witV4(127, 0, 0, 1, port)).has_value());
    // Then it drops the socket, the last handle: the listener closes.
    REQUIRE(world.await("drop-socket", { 0 }) == 0);
    auto outcome = std::string {};
    world.turnUntil([&] {
        auto second = world.tcp();
        auto const connected = world.connect(*second, witV4(127, 0, 0, 1, port));
        outcome = connected ? "connected" : caseOf(connected);
        return outcome == "connection-refused";
    });
    CHECK(outcome == "connection-refused");
}

TEST_CASE("TcpTransitionRows.complete")
{
    // Every tcp-socket method of the WIT has one row, or answers in every state.
    constexpr auto Prefix = std::string_view { "wasi:sockets/types#tcp-socket." };
    auto methods = std::size_t { 0 };
    for (auto const& function: generated::boundFunctions())
    {
        if (!function.path.starts_with(Prefix) || function.path == "wasi:sockets/types#tcp-socket.create")
            continue;
        auto const name = function.path.substr(Prefix.size());
        INFO(name);
        auto const rows =
            std::ranges::count(sockets::TcpTransitionRows, name, &sockets::TcpTransitionRow::operation);
        auto const stateless = std::ranges::count(sockets::TcpStatelessOperations, name);
        CHECK(rows + stateless == 1);
        ++methods;
    }
    CHECK(methods == sockets::TcpTransitionRows.size() + sockets::TcpStatelessOperations.size());
}

TEST_CASE("SocketErrorRows.complete")
{
    for (auto const index: std::views::iota(std::size_t { 0 }, sockets::SocketErrorRows.size()))
    {
        INFO(index);
        CHECK(std::to_underlying(sockets::SocketErrorRows[index].from) == index);
    }
    CHECK(sockets::SocketErrorRows.size() == std::to_underlying(core::net::NetErrorCode::Last));
    // Every WIT case is reachable: from a code, a system row, or the host's own checks.
    for (auto const index: std::views::iota(std::size_t { 0 }, sockets::SocketErrorLabels.size()))
    {
        auto const error = static_cast<SocketError>(index);
        INFO(sockets::SocketErrorLabels[index]);
        auto const fromCode =
            std::ranges::count(sockets::SocketErrorRows, error, &sockets::SocketErrorRow::to);
        auto const fromSystem =
            std::ranges::count(sockets::socketSystemRows(), error, &sockets::SocketSystemRow::to);
        auto const fromHost = std::ranges::count(sockets::HostPolicySocketErrors, error);
        CHECK(fromCode + fromSystem + fromHost > 0);
    }
}

TEST_CASE("SocketErrorRows.systemCodes")
{
#ifndef _WIN32
    auto const systemError = [](int code) {
        return core::net::makeNetError(core::net::NetErrorCode::SystemError, code, "test");
    };
    CHECK(sockets::socketErrorOf(systemError(EPIPE)) == SocketError::ConnectionBroken);
    CHECK(sockets::socketErrorOf(systemError(ECONNABORTED)) == SocketError::ConnectionAborted);
    CHECK(sockets::socketErrorOf(systemError(ENOTCONN)) == SocketError::InvalidState);
    CHECK(sockets::socketErrorOf(systemError(EINVAL)) == SocketError::InvalidState);
    CHECK(sockets::socketErrorOf(systemError(EIO)) == SocketError::Other);
#endif
    CHECK(sockets::socketErrorOf(core::net::makeNetError(core::net::NetErrorCode::ConnReset, 0, "test"))
          == SocketError::ConnectionReset);
    CHECK(testing::labelOf(sockets::socketErrorCodeOf(SocketError::DatagramTooLarge))
          == "datagram-too-large");
}

namespace
{

/// A socket factory whose every socket the system refuses, as at a descriptor limit.
class RefusingSocketFactory final: public policy::ISocketFactory
{
  public:
    [[nodiscard]] std::expected<std::shared_ptr<core::net::ITcpSocket>, core::net::NetError> openTcp(
        core::net::AddressFamily /*family*/) override
    {
        return std::unexpected { core::net::makeNetError(core::net::NetErrorCode::ResourceExhausted) };
    }

    [[nodiscard]] std::expected<std::shared_ptr<core::net::IAsyncDatagramSocket>, core::net::NetError>
    openUdp(core::net::AddressFamily /*family*/) override
    {
        return std::unexpected { core::net::makeNetError(core::net::NetErrorCode::ResourceExhausted) };
    }
};

} // namespace

TEST_CASE("Tcp.socketTheSystemRefuses")
{
    auto world = SocketWorld {};
    auto refusing = RefusingSocketFactory {};
    auto environment = world.environment;
    environment.factory = &refusing;
    auto host = sockets::HostSockets { environment };
    auto call = world.call();
    auto const tcp = host.tcpSocketCreate(call, testing::socketTypes::IpAddressFamily::Ipv4);
    REQUIRE(tcp.has_value());
    CHECK(caseOf(*tcp) == "out-of-memory");
    auto const udp = host.udpSocketCreate(call, testing::socketTypes::IpAddressFamily::Ipv4);
    REQUIRE(udp.has_value());
    CHECK(caseOf(*udp) == "out-of-memory");
}

TEST_CASE("Tcp.acceptPastTheQuotaIsSkipped")
{
    // The context may hold one socket: the first connection accepted becomes it, the next is closed and
    // skipped, and the guest's accept waits on for one it may hold.
    auto limits = WasiLimits {};
    limits.maxSockets = 1;
    auto world = SocketWorld { testing::loopbackPolicy(), limits };
    auto& listening = world.give(0);
    bindLoopback(world, listening);
    REQUIRE(world.await("listen", { 0 }) == 0);
    auto const port = localPortOf(world, listening);
    auto first = world.tcp();
    REQUIRE(world.connect(*first, witV4(127, 0, 0, 1, port)).has_value());
    auto second = world.tcp();
    REQUIRE(world.connect(*second, witV4(127, 0, 0, 1, port)).has_value());
    CHECK(world.await("accept", { 1 }) >> 4U == 1);
    auto driven = world.rig().call("accept", { 2 });
    world.turnFor(100ms);
    driven = world.rig().resume();
    CHECK(driven.end == testing::CallEnd::Blocked);
}

TEST_CASE("TcpStates.maskOfStates")
{
    // A mask holds bit i for TcpState i, as the transition rows are written (at compile time).
    CHECK(sockets::statesOf() == 0);
    CHECK(sockets::statesOf(TcpState::Unbound, TcpState::Bound) == 0b11);
    CHECK((sockets::OpenStates & sockets::statesOf(TcpState::Closed)) == 0);
}

TEST_CASE("ContextQuota.limitOfNone")
{
    // A context allowed no socket is refused its first and holds nothing; leaving what it never entered is a
    // no-op.
    auto quota = sockets::ContextQuota {};
    CHECK_FALSE(quota.enter(nullptr, 0));
    quota.leave(nullptr);
    CHECK(quota.enter(nullptr, 1));
    CHECK_FALSE(quota.enter(nullptr, 1));
    quota.leave(nullptr);
    CHECK(quota.enter(nullptr, 1));
}
