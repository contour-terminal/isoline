// SPDX-License-Identifier: Apache-2.0
// wasi:sockets' UDP (P14b Task 9): bind, connect, disconnect, send and receive through the policed factory;
// each direction a first-in-first-out lane, so core-cpp sees one send and one receive in flight; the argument
// checks of send; a Connect check per datagram. Loopback only, every wait bounded.

#include <core/async/StopToken.hpp>
#include <core/async/Task.hpp>
#include <core/net/IAsyncDatagramSocket.hpp>
#include <core/net/IpSocketAddress.hpp>
#include <core/net/SocketAddress.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/wasi/sockets/Addresses.hpp>
#include <isoline/wasi/sockets/HostUdpSocket.hpp>
#include <isoline/wasi/testing/SocketWorld.hpp>

using namespace isoline::wasi;
using core::net::AddressFamily;
using isoline::wasi::testing::caseOf;
using isoline::wasi::testing::policyOf;
using isoline::wasi::testing::portOf;
using isoline::wasi::testing::SocketWorld;
using isoline::wasi::testing::witV4;
using isoline::wasi::testing::witV6;
using policy::NetworkOperation;
using namespace std::chrono_literals;
namespace types = isoline::wasi::generated::sockets::types;
namespace typed = isoline::component::api::typed;

namespace
{

using SendResult = typed::HostResult<std::expected<typed::Unit, types::ErrorCode>>;
using ReceiveResult = typed::HostResult<
    std::expected<std::tuple<std::vector<uint8_t>, types::IpSocketAddress>, types::ErrorCode>>;

/// A core-cpp datagram socket on 127.0.0.1 at a free port, outside the guest's policy: the peer.
struct Peer
{
    explicit Peer(core::net::EventLoop& loop)
    {
        auto opened = core::net::openAsyncDatagramSocket(loop, AddressFamily::Ipv4);
        REQUIRE(opened.has_value());
        socket = std::move(*opened);
        REQUIRE(socket
                    ->bind(core::net::toEndpoint(core::net::IpSocketAddress {
                        .address = core::net::Ipv4Address { .octets = { 127, 0, 0, 1 } } }))
                    .has_value());
        auto const local = socket->localEndpoint();
        REQUIRE(local.has_value());
        port = core::net::toIpSocketAddress(*local)->port;
    }

    /// Receives one datagram, driving @p loop (bounded).
    [[nodiscard]] core::net::AsyncDatagram receive(core::net::EventLoop& loop) const
    {
        auto received = loop.blockOn(socket->receive(65'535));
        REQUIRE(received.has_value());
        return std::move(*received);
    }

    std::unique_ptr<core::net::IAsyncDatagramSocket> socket; ///< The socket.
    uint16_t port = 0;                                       ///< Its port.
};

/// A UDP world: a SocketWorld whose sockets are UDP ones, held by the test.
struct UdpWorld
{
    explicit UdpWorld(policy::NetworkPolicy network = testing::loopbackPolicy(), WasiLimits limits = {}):
        world { std::move(network), limits }
    {
    }

    /// A new unbound UDP socket of @p family.
    [[nodiscard]] std::unique_ptr<sockets::HostUdpSocket> udp(AddressFamily family = AddressFamily::Ipv4)
    {
        auto socket = world.spy.openUdp(family);
        REQUIRE(socket.has_value());
        return std::make_unique<sockets::HostUdpSocket>(
            family, std::move(*socket), world.environment, nullptr);
    }

    /// Sends @p data to @p remote through @p socket, driving the loop to the end.
    [[nodiscard]] std::expected<typed::Unit, types::ErrorCode> send(
        sockets::HostUdpSocket& socket,
        std::vector<uint8_t> data,
        std::optional<types::IpSocketAddress> remote)
    {
        auto result = world.loop.blockOn(socket.send(world.call(), std::move(data), std::move(remote)));
        REQUIRE(result.has_value());
        return std::move(*result);
    }

    /// Binds @p socket to 127.0.0.1:0 (REQUIREd).
    void bindLoopback(sockets::HostUdpSocket& socket)
    {
        auto call = world.call();
        REQUIRE(socket.bind(call, witV4(127, 0, 0, 1, 0))->has_value());
    }

    /// The local port of @p socket.
    [[nodiscard]] uint16_t portOfSocket(sockets::HostUdpSocket& socket)
    {
        auto call = world.call();
        auto const local = socket.getLocalAddress(call);
        REQUIRE(local->has_value());
        return portOf(**local);
    }

    SocketWorld world;
};

/// Starts @p task on the test's thread, stopped by @p stop.
template <typename T>
void start(core::async::Task<T>& task, core::async::StopSource const& stop)
{
    task.handle().promise().setStopToken(stop.get_token());
    task.handle().resume();
}

} // namespace

TEST_CASE("Udp.sendReceiveLoopback")
{
    auto udp = UdpWorld {};
    auto sender = udp.udp();
    auto receiver = udp.udp();
    udp.bindLoopback(*sender);
    udp.bindLoopback(*receiver);
    auto const receiverPort = udp.portOfSocket(*receiver);
    REQUIRE(udp.send(*sender, { 'x' }, witV4(127, 0, 0, 1, receiverPort)).has_value());
    auto received = udp.world.loop.blockOn(receiver->receive(udp.world.call()));
    REQUIRE(received.has_value());
    REQUIRE(received->has_value());
    auto const& [data, from] = **received;
    CHECK(data == std::vector<uint8_t> { 'x' });
    CHECK(sockets::addressOf(from) == sockets::addressOf(witV4(127, 0, 0, 1, udp.portOfSocket(*sender))));
}

TEST_CASE("Udp.concurrentSendsQueued")
{
    auto udp = UdpWorld {};
    auto peer = Peer { udp.world.loop };
    auto sender = udp.udp();
    auto stop = core::async::StopSource {};
    auto sends = std::vector<core::async::Task<SendResult>> {};
    for (auto const index: std::views::iota(uint8_t { 0 }, uint8_t { 10 }))
    {
        sends.push_back(sender->send(udp.world.call(), { index }, witV4(127, 0, 0, 1, peer.port)));
        start(sends.back(), stop);
    }
    for (auto const index: std::views::iota(uint8_t { 0 }, uint8_t { 10 }))
    {
        auto const datagram = peer.receive(udp.world.loop);
        REQUIRE(datagram.payload.size() == 1);
        CHECK(static_cast<uint8_t>(datagram.payload[0]) == index);
    }
    udp.world.turnUntil([&] { return std::ranges::all_of(sends, [](auto& send) { return send.done(); }); });
    for (auto& send: sends)
    {
        REQUIRE(send.done());
        CHECK(send.result()->has_value());
    }
    CHECK(udp.world.spy.datagrams->mostSendsInFlight == 1);
}

TEST_CASE("Udp.queueCap")
{
    auto limits = WasiLimits {};
    limits.maxQueuedDatagramOperations = 2;
    auto udp = UdpWorld { testing::loopbackPolicy(), limits };
    auto socket = udp.udp();
    udp.bindLoopback(*socket);
    auto stop = core::async::StopSource {};
    auto receives = std::vector<core::async::Task<ReceiveResult>> {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, 3))
    {
        receives.push_back(socket->receive(udp.world.call()));
        start(receives.back(), stop);
    }
    udp.world.turnUntil([&] { return receives[2].done() && std::get<1>(socket->queued()) == 2; });
    REQUIRE(receives[2].done());
    CHECK(caseOf(*receives[2].result()) == "out-of-memory");
    CHECK(std::get<1>(socket->queued()) == 2);
    // Cancelled, the queued ones leave their lane.
    stop.request_stop();
    udp.world.turnUntil([&] { return std::get<1>(socket->queued()) == 0; });
    CHECK(std::get<1>(socket->queued()) == 0);
}

TEST_CASE("Udp.addressFamilyIsTheCreatedOne")
{
    // A substitute of the 100 % check (tests/wasi/Substitutes.hpp): no pinned guest asks.
    auto udp = UdpWorld {};
    auto call = udp.world.call();
    CHECK(*udp.udp()->getAddressFamily(call) == types::IpAddressFamily::Ipv4);
    CHECK(*udp.udp(AddressFamily::Ipv6)->getAddressFamily(call) == types::IpAddressFamily::Ipv6);
}

TEST_CASE("Udp.unconnectedSendNone")
{
    auto udp = UdpWorld {};
    auto socket = udp.udp();
    CHECK(caseOf(udp.send(*socket, { 1 }, std::nullopt)) == "invalid-argument");
}

TEST_CASE("Udp.sendArguments")
{
    auto udp = UdpWorld { policy::NetworkPolicy::allowAll() };
    auto v4 = udp.udp();
    auto v6 = udp.udp(AddressFamily::Ipv6);
    auto const mapped = std::array<uint16_t, 8> { 0, 0, 0, 0, 0, 0xffff, 0x7f00, 0x0001 };
    CHECK(caseOf(udp.send(*v4, { 1 }, witV6({ 0, 0, 0, 0, 0, 0, 0, 1 }, 9))) == "invalid-argument");
    CHECK(caseOf(udp.send(*v4, { 1 }, witV4(0, 0, 0, 0, 9))) == "invalid-argument");
    CHECK(caseOf(udp.send(*v4, { 1 }, witV4(127, 0, 0, 1, 0))) == "invalid-argument");
    CHECK(caseOf(udp.send(*v6, { 1 }, witV6(mapped, 9))) == "invalid-argument");
    auto call = udp.world.call();
    CHECK(caseOf(*v6->connect(call, witV6(mapped, 9))) == "invalid-argument");
    CHECK(caseOf(*v6->bind(call, witV6(mapped, 0))) == "invalid-argument");
}

TEST_CASE("Udp.connectedSendToOtherRemote")
{
    auto udp = UdpWorld {};
    auto first = Peer { udp.world.loop };
    auto second = Peer { udp.world.loop };
    auto socket = udp.udp();
    auto call = udp.world.call();
    REQUIRE(socket->connect(call, witV4(127, 0, 0, 1, first.port))->has_value());
    CHECK(caseOf(udp.send(*socket, { 1 }, witV4(127, 0, 0, 1, second.port))) == "invalid-argument");
    // The same remote, named: sent.
    REQUIRE(udp.send(*socket, { 2 }, witV4(127, 0, 0, 1, first.port)).has_value());
    CHECK(static_cast<uint8_t>(first.receive(udp.world.loop).payload[0]) == 2);
}

TEST_CASE("Udp.reconnect")
{
    auto udp = UdpWorld {};
    auto first = Peer { udp.world.loop };
    auto second = Peer { udp.world.loop };
    auto socket = udp.udp();
    auto call = udp.world.call();
    REQUIRE(socket->connect(call, witV4(127, 0, 0, 1, first.port))->has_value());
    REQUIRE(socket->connect(call, witV4(127, 0, 0, 1, second.port))->has_value());
    auto const remote = socket->getRemoteAddress(call);
    REQUIRE(remote->has_value());
    CHECK(portOf(**remote) == second.port);
    REQUIRE(udp.send(*socket, { 7 }, std::nullopt).has_value());
    CHECK(static_cast<uint8_t>(second.receive(udp.world.loop).payload[0]) == 7);
    // Disconnected, it sends anywhere again, and has no remote.
    REQUIRE(socket->disconnect(call)->has_value());
    CHECK(caseOf(*socket->getRemoteAddress(call)) == "invalid-state");
    REQUIRE(udp.send(*socket, { 8 }, witV4(127, 0, 0, 1, first.port)).has_value());
    CHECK(static_cast<uint8_t>(first.receive(udp.world.loop).payload[0]) == 8);
}

TEST_CASE("Udp.disconnectUnconnected")
{
    auto udp = UdpWorld {};
    auto socket = udp.udp();
    auto call = udp.world.call();
    CHECK(caseOf(*socket->disconnect(call)) == "invalid-state");
}

TEST_CASE("Udp.receiveUnbound")
{
    auto udp = UdpWorld {};
    auto socket = udp.udp();
    auto received = udp.world.loop.blockOn(socket->receive(udp.world.call()));
    REQUIRE(received.has_value());
    CHECK(caseOf(*received) == "invalid-state");
    auto call = udp.world.call();
    CHECK(caseOf(*socket->getLocalAddress(call)) == "invalid-state");
}

TEST_CASE("Udp.bindTwice")
{
    auto udp = UdpWorld {};
    auto socket = udp.udp();
    udp.bindLoopback(*socket);
    auto call = udp.world.call();
    CHECK(caseOf(*socket->bind(call, witV4(127, 0, 0, 1, 0))) == "invalid-state");
}

TEST_CASE("Udp.datagramTooLarge")
{
    auto udp = UdpWorld {};
    auto peer = Peer { udp.world.loop };
    auto socket = udp.udp();
    CHECK(caseOf(udp.send(*socket, std::vector<uint8_t>(70'000), witV4(127, 0, 0, 1, peer.port)))
          == "datagram-too-large");
}

// It is refused before it is queued: a socket whose queue takes none answers the same, and a smaller one is
// the queue's to refuse.
TEST_CASE("Udp.datagramTooLargeIsNotQueued")
{
    auto udp = UdpWorld { testing::loopbackPolicy(), WasiLimits { .maxQueuedDatagramOperations = 0 } };
    auto peer = Peer { udp.world.loop };
    auto socket = udp.udp();
    auto const to = witV4(127, 0, 0, 1, peer.port);
    CHECK(caseOf(udp.send(*socket, std::vector<uint8_t>(65'528), to)) == "datagram-too-large");
    CHECK(caseOf(udp.send(*socket, std::vector<uint8_t>(65'527), to)) == "out-of-memory");
}

TEST_CASE("Udp.deniedDestination")
{
    auto udp = UdpWorld { policyOf({ { NetworkOperation::Connect, "127.0.0.1:5000" } }) };
    auto socket = udp.udp();
    CHECK(caseOf(udp.send(*socket, { 1 }, witV4(127, 0, 0, 1, 5001))) == "access-denied");
    CHECK(udp.send(*socket, { 1 }, witV4(127, 0, 0, 1, 5000)).has_value());
    // Each datagram is checked on its own: no state per destination, every refusal the same.
    for (auto const port: std::views::iota(uint16_t { 6000 }, uint16_t { 6100 }))
        CHECK(caseOf(udp.send(*socket, { 1 }, witV4(127, 0, 0, 1, port))) == "access-denied");
    CHECK(std::get<0>(socket->queued()) == 0);
}

TEST_CASE("Udp.optionRows")
{
    auto udp = UdpWorld {};
    auto socket = udp.udp();
    auto call = udp.world.call();
    REQUIRE(socket->setUnicastHopLimit(call, 42)->has_value());
    CHECK(*socket->getUnicastHopLimit(call) == uint8_t { 42 });
    CHECK(caseOf(*socket->setUnicastHopLimit(call, 0)) == "invalid-argument");
    REQUIRE(socket->setReceiveBufferSize(call, 65'536)->has_value());
    CHECK(socket->getReceiveBufferSize(call)->value() >= 65'536);
    REQUIRE(socket->setSendBufferSize(call, 65'536)->has_value());
    CHECK(socket->getSendBufferSize(call)->value() >= 65'536);
    CHECK(caseOf(*socket->setSendBufferSize(call, 0)) == "invalid-argument");
}

TEST_CASE("Udp.socketCapSharedWithTcp")
{
    auto limits = WasiLimits {};
    limits.maxSockets = 2;
    auto udp = UdpWorld { testing::loopbackPolicy(), limits };
    auto host = sockets::HostSockets { udp.world.environment };
    auto call = udp.world.call();
    auto const tcp = host.tcpSocketCreate(call, types::IpAddressFamily::Ipv4);
    REQUIRE(tcp.has_value());
    REQUIRE(tcp->has_value());
    auto const first = host.udpSocketCreate(call, types::IpAddressFamily::Ipv4);
    REQUIRE(first.has_value());
    REQUIRE(first->has_value());
    auto const second = host.udpSocketCreate(call, types::IpAddressFamily::Ipv4);
    REQUIRE(second.has_value());
    CHECK(caseOf(*second) == "out-of-memory");
}

TEST_CASE("Udp.cancelledReceiveReleasesSocket")
{
    // The UDP twin of TcpData.droppedReceiveReleasesSocket: receive is a subtask, not a stream, so the guest
    // gives a waiting receive up by cancelling it. The receive ends now, and the socket dropped after it
    // closes now: its port is free again, though no datagram ever came.
    auto udp = UdpWorld {};
    auto socket = udp.udp();
    udp.bindLoopback(*socket);
    auto const port = udp.portOfSocket(*socket);
    auto stop = core::async::StopSource {};
    auto receive = socket->receive(udp.world.call());
    start(receive, stop);
    udp.world.turnFor(5ms);
    REQUIRE_FALSE(receive.done());
    stop.request_stop();
    udp.world.turnUntil([&] { return receive.done(); });
    CHECK(receive.done());
    socket.reset();
    auto isRebound = false;
    udp.world.turnUntil([&] {
        auto const rebound = core::net::openAsyncDatagramSocket(udp.world.loop, AddressFamily::Ipv4);
        REQUIRE(rebound.has_value());
        isRebound = (*rebound)
                        ->bind(core::net::toEndpoint(core::net::IpSocketAddress {
                            .address = core::net::Ipv4Address { .octets = { 127, 0, 0, 1 } }, .port = port }))
                        .has_value();
        return isRebound;
    });
    CHECK(isRebound);
}
