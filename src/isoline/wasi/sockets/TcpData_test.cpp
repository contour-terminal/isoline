// SPDX-License-Identifier: Apache-2.0
// wasi:sockets' TCP data (P14b Task 8): send pumps the guest's stream into the connection and half-closes it
// at the stream's end; receive pumps the connection into a stream the guest reads, on demand only; each may
// be called once per socket, ever (WIT); the streams keep working after the guest dropped the socket handle.
// Loopback only, every wait bounded.

#include <core/async/Task.hpp>
#include <core/net/IListener.hpp>
#include <core/net/ISocket.hpp>
#include <core/net/ITcpSocket.hpp>
#include <core/net/IpSocketAddress.hpp>
#include <core/net/SocketAddress.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/wasi/Pump.hpp>
#include <isoline/wasi/sockets/ErrorMapping.hpp>
#include <isoline/wasi/sockets/HostTcpSocket.hpp>
#include <isoline/wasi/testing/CliGuest.hpp>
#include <isoline/wasi/testing/SocketWorld.hpp>

#ifndef _WIN32
    #include <sys/socket.h>

    #include <unistd.h>

    #include <netinet/in.h>
#endif

using namespace isoline::wasi;
using core::net::AddressFamily;
using isoline::wasi::sockets::SocketError;
using isoline::wasi::testing::CopyStatus;
using isoline::wasi::testing::countOf;
using isoline::wasi::testing::patternSum;
using isoline::wasi::testing::PeerRead;
using isoline::wasi::testing::SocketWorld;
using isoline::wasi::testing::statusOf;
using isoline::wasi::testing::witV4;
using namespace std::chrono_literals;

namespace
{

/// The peer: a loopback server that accepts one connection.
class Peer
{
  public:
    explicit Peer(core::net::EventLoop& loop): _loop { &loop }, _server { loop }, port { _server.port } {}

    /// Accepts the connection (driving the loop).
    void accept() { connection = _server.accept(); }

    /// Reads until the end, in the background; then writes @p reply (a pattern of that many bytes) and
    /// closes.
    void readAllThenReply(std::size_t reply)
    {
        _loop->spawn(testing::readAllThenReply(connection, read, reply));
    }

  private:
    core::net::EventLoop* _loop;
    testing::LoopbackServer _server;

  public:
    uint16_t port = 0;                                             ///< Its port.
    std::shared_ptr<core::net::ISocket> connection;                ///< The accepted connection.
    std::shared_ptr<PeerRead> read = std::make_shared<PeerRead>(); ///< What it read.
};

/// A world whose guest holds, in slot 0, a socket connected to a fresh peer.
struct Connected
{
    explicit Connected(WasiLimits limits = {}):
        world { testing::loopbackPolicy(), limits }, peer { world.loop }, socket { &world.give(0) }
    {
        REQUIRE(world.connect(*socket, witV4(127, 0, 0, 1, peer.port)).has_value());
        peer.accept();
    }

    SocketWorld world;
    Peer peer;
    sockets::HostTcpSocket* socket = nullptr;
};

} // namespace

TEST_CASE("TcpData.echoOneMiB")
{
    constexpr auto Total = std::size_t { 1 } << 20U;
    auto connected = Connected {};
    auto& world = connected.world;
    connected.peer.readAllThenReply(Total);
    REQUIRE(world.await("receive-open", { 0 }) == 0);
    REQUIRE(world.await("send-open", { 0 }) == 0);
    CHECK(world.await("send-pattern", { static_cast<uint32_t>(Total) }) == Total);
    REQUIRE(world.await("close-out") == 0);
    // The future resolves once everything was written and the write side shut down: the peer saw the end.
    CHECK(world.await("send-future") == 0);
    CHECK(world.await("read-all", { 16384 }) == Total);
    CHECK(world.await("sum") == patternSum(Total));
    CHECK(world.await("receive-future") == 0);
    CHECK(connected.peer.read->bytes == Total);
    CHECK(connected.peer.read->sum == patternSum(Total));
    CHECK(connected.peer.read->ended);
}

TEST_CASE("TcpData.neverReadIsBounded")
{
    // The peer sends 64 MiB the guest never reads: the pump reads on demand only, so the host holds nothing
    // of it, and the peer's write stalls on the kernel's buffers.
    auto limits = WasiLimits {};
    limits.maxReadChunk = 1024;
    auto connected = Connected { limits };
    auto& world = connected.world;
    REQUIRE(world.await("receive-open", { 0 }) == 0);
    auto const written = std::make_shared<std::size_t>(0);
    world.loop.spawn([](std::shared_ptr<core::net::ISocket> socket,
                        std::shared_ptr<std::size_t> total) -> core::async::Task<void> {
        auto const chunk = std::vector<std::byte>(std::size_t { 1 } << 20U);
        while (*total < (std::size_t { 64 } << 20U))
        {
            auto const count = co_await socket->write(chunk);
            if (!count)
                break;
            *total += *count;
        }
    }(connected.peer.connection, written));
    world.turnFor(300ms);
    CHECK(*written < (std::size_t { 64 } << 20U));
    // One read takes at most maxReadChunk, whatever the guest asks for.
    CHECK(countOf(world.await("read", { 32768 })) == 1024);
    connected.peer.connection->close();
    world.turnFor(10ms);
}

TEST_CASE("TcpData.sendOnceEver")
{
    auto connected = Connected {};
    auto& world = connected.world;
    REQUIRE(world.await("send-open", { 0 }) == 0);
    REQUIRE(world.await("close-out") == 0);
    CHECK(world.await("send-future") == 0);
    // A second send: its future is invalid-state.
    REQUIRE(world.await("send-open", { 0 }) == 0);
    CHECK(world.await("send-future") == testing::futureError(std::to_underlying(SocketError::InvalidState)));
    // The same for receive: a closed stream and invalid-state.
    REQUIRE(world.await("receive-open", { 0 }) == 0);
    REQUIRE(world.await("receive-open", { 0 }) == 0);
    CHECK(statusOf(world.await("read", { 10 })) == CopyStatus::Dropped);
    CHECK(world.await("receive-future")
          == testing::futureError(std::to_underlying(SocketError::InvalidState)));
}

TEST_CASE("TcpData.streamsPastTheBudgetAreOutOfMemory")
{
    auto connected = Connected { WasiLimits { .maxStreamHostBytes = PumpHeldBytes - 1 } };
    auto& world = connected.world;
    auto const failure = testing::futureError(std::to_underlying(SocketError::OutOfMemory));
    REQUIRE(world.await("send-open", { 0 }) == 0);
    CHECK(world.await("send-future") == failure);
    REQUIRE(world.await("receive-open", { 0 }) == 0);
    CHECK(statusOf(world.await("read", { 10 })) == CopyStatus::Dropped);
    CHECK(world.await("receive-future") == failure);
}

TEST_CASE("TcpData.notConnectedIsInvalidState")
{
    auto world = SocketWorld {};
    std::ignore = world.give(0);
    REQUIRE(world.await("send-open", { 0 }) == 0);
    CHECK(world.await("send-future") == testing::futureError(std::to_underlying(SocketError::InvalidState)));
    REQUIRE(world.await("receive-open", { 0 }) == 0);
    CHECK(statusOf(world.await("read", { 10 })) == CopyStatus::Dropped);
    CHECK(world.await("receive-future")
          == testing::futureError(std::to_underlying(SocketError::InvalidState)));
}

TEST_CASE("Tcp.socketDroppedStreamsContinue")
{
    constexpr auto Total = std::size_t { 256 } * 1024;
    auto connected = Connected {};
    auto& world = connected.world;
    connected.peer.readAllThenReply(Total);
    REQUIRE(world.await("receive-open", { 0 }) == 0);
    REQUIRE(world.await("send-open", { 0 }) == 0);
    // The guest drops the socket handle mid-transfer: both streams complete.
    CHECK(world.await("send-pattern", { 1000 }) == 1000);
    REQUIRE(world.await("drop-socket", { 0 }) == 0);
    CHECK(world.await("send-pattern", { static_cast<uint32_t>(Total - 1000) }) == Total - 1000);
    REQUIRE(world.await("close-out") == 0);
    CHECK(world.await("send-future") == 0);
    CHECK(world.await("read-all", { 16384 }) == Total);
    CHECK(world.await("receive-future") == 0);
    CHECK(connected.peer.read->bytes == Total);
}

TEST_CASE("TcpData.resetIsConnectionReset")
{
#ifdef _WIN32
    SKIP("the peer's reset is made with POSIX SO_LINGER; Windows' rows are native Windows CI's");
#else
    auto world = SocketWorld {};
    auto const peer = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(peer >= 0);
    auto address = sockaddr_in {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    auto length = static_cast<socklen_t>(sizeof(address));
    REQUIRE(::bind(peer, reinterpret_cast<sockaddr const*>(&address), length) == 0);
    REQUIRE(::listen(peer, 1) == 0);
    REQUIRE(::getsockname(peer, reinterpret_cast<sockaddr*>(&address), &length) == 0);
    auto& socket = world.give(0);
    REQUIRE(world.connect(socket, witV4(127, 0, 0, 1, ntohs(address.sin_port))).has_value());
    auto const accepted = ::accept(peer, nullptr, nullptr);
    REQUIRE(accepted >= 0);
    REQUIRE(::write(accepted, "abc", 3) == 3);
    REQUIRE(world.await("receive-open", { 0 }) == 0);
    CHECK(countOf(world.await("read", { 3 })) == 3);
    auto const linger = ::linger { .l_onoff = 1, .l_linger = 0 };
    REQUIRE(::setsockopt(accepted, SOL_SOCKET, SO_LINGER, &linger, sizeof(linger)) == 0);
    ::close(accepted);
    ::close(peer);
    CHECK(statusOf(world.await("read", { 10 })) == CopyStatus::Dropped);
    CHECK(world.await("receive-future")
          == testing::futureError(std::to_underlying(SocketError::ConnectionReset)));
#endif
}

TEST_CASE("TcpData.droppedReceiveReleasesSocket")
{
    // The guest's read waits on a peer that sends nothing; the guest cancels it, drops the stream and the
    // socket. The pending read is cancelled with the stream, so the connection closes now: the peer sees the
    // end, rather than the socket being held until the peer sends or closes.
    auto connected = Connected {};
    auto& world = connected.world;
    REQUIRE(world.await("receive-open", { 0 }) == 0);
    REQUIRE(world.await("read-start", { 10 }) == 0xffff'ffffU);
    world.turnFor(20ms);
    REQUIRE(statusOf(world.await("read-cancel")) == CopyStatus::Cancelled);
    REQUIRE(world.await("drop-in") == 0);
    REQUIRE(world.await("drop-socket", { 0 }) == 0);
    auto const read = connected.peer.read;
    world.loop.spawn([](std::shared_ptr<core::net::ISocket> socket,
                        std::shared_ptr<PeerRead> peerRead) -> core::async::Task<void> {
        auto buffer = std::vector<std::byte>(16);
        auto const count = co_await socket->read(buffer);
        peerRead->ended = !count || *count == 0;
    }(connected.peer.connection, read));
    world.turnUntil([&] { return read->ended; });
    CHECK(read->ended);
    connected.peer.connection->close();
    world.turnFor(10ms);
}

TEST_CASE("TcpData.unreadBytesGoWithTheStream")
{
    // The guest takes less than arrived and drops the stream: what it left is discarded with it, as a
    // shutdown(SHUT_RD) discards the receive queue (WIT).
    auto connected = Connected {};
    auto& world = connected.world;
    world.loop.spawn([](std::shared_ptr<core::net::ISocket> socket) -> core::async::Task<void> {
        auto const bytes = std::vector<std::byte>(64, std::byte { 1 });
        std::ignore = co_await socket->write(bytes);
    }(connected.peer.connection));
    world.turnFor(20ms);
    REQUIRE(world.await("receive-open", { 0 }) == 0);
    CHECK(countOf(world.await("read", { 2 })) == 2);
    REQUIRE(world.await("drop-in") == 0);
    world.turnFor(20ms);
}

#ifndef _WIN32
namespace
{

/// A world whose guest holds, in slot 0, a socket whose peer reset the connection (SO_LINGER 0).
struct Reset
{
    Reset()
    {
        auto const peer = ::socket(AF_INET, SOCK_STREAM, 0);
        REQUIRE(peer >= 0);
        auto address = sockaddr_in {};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        auto length = static_cast<socklen_t>(sizeof(address));
        REQUIRE(::bind(peer, reinterpret_cast<sockaddr const*>(&address), length) == 0);
        REQUIRE(::listen(peer, 1) == 0);
        REQUIRE(::getsockname(peer, reinterpret_cast<sockaddr*>(&address), &length) == 0);
        auto& socket = world.give(0);
        REQUIRE(world.connect(socket, witV4(127, 0, 0, 1, ntohs(address.sin_port))).has_value());
        auto const accepted = ::accept(peer, nullptr, nullptr);
        REQUIRE(accepted >= 0);
        auto const linger = ::linger { .l_onoff = 1, .l_linger = 0 };
        REQUIRE(::setsockopt(accepted, SOL_SOCKET, SO_LINGER, &linger, sizeof(linger)) == 0);
        ::close(accepted);
        ::close(peer);
        world.turnFor(20ms);
    }

    SocketWorld world;
};

} // namespace

TEST_CASE("TcpData.sendAfterResetFails")
{
    // The write the guest's bytes go to fails: the send future carries the error.
    auto reset = Reset {};
    auto& world = reset.world;
    REQUIRE(world.await("send-open", { 0 }) == 0);
    std::ignore = world.await("send-pattern", { 1U << 16U });
    REQUIRE(world.await("close-out") == 0);
    CHECK(world.await("send-future") != 0);
}
#endif
