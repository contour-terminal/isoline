// SPDX-License-Identifier: Apache-2.0
// What a guest may make the WASI host hold at the network boundary (P14b Task 19), measured by the replaced
// operator new (AllocationCounter.cpp): a receive length the guest lies about is cut to the host's read
// chunk, connections a guest's listener never accepts stay in the kernel's backlog rather than the host, and
// five hundred sockets whose handles the guest dropped first still finish their streams, leaving nothing
// behind (LeakSanitizer, in an ASan build, checks the last at exit). Loopback only, every wait bounded.

#include <core/net/ISocket.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <ranges>
#include <utility>
#include <vector>

#include "AllocationCounter.hpp"
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/sockets/HostTcpSocket.hpp>
#include <isoline/wasi/testing/CliGuest.hpp>
#include <isoline/wasi/testing/SocketWorld.hpp>

#ifdef _WIN32
    #include <winsock2.h>
#else
    #include <sys/resource.h>
    #include <sys/socket.h>

    #include <fcntl.h>
    #include <unistd.h>

    #include <arpa/inet.h>
    #include <netinet/in.h>
#endif

using isoline::testing::AllocationScope;
using isoline::wasi::WasiLimits;
using isoline::wasi::testing::CopyStatus;
using isoline::wasi::testing::countOf;
using isoline::wasi::testing::LoopbackServer;
using isoline::wasi::testing::patternSum;
using isoline::wasi::testing::PeerRead;
using isoline::wasi::testing::SocketWorld;
using isoline::wasi::testing::statusOf;
using isoline::wasi::testing::witV4;
using namespace std::chrono_literals;

namespace
{

#ifdef _WIN32
using RawSocket = SOCKET;
#else
using RawSocket = int;
#endif

/// The descriptors a test may open beside what the process already holds: the soft limit raised toward
/// @p wanted (up to the hard limit), less a margin for the rest of the process.
/// @param wanted How many the test would like.
/// @return How many it may open; @p wanted where descriptors are not counted (Windows).
[[nodiscard]] std::size_t descriptorBudget(std::size_t wanted)
{
#ifdef _WIN32
    return wanted;
#else
    constexpr auto Margin = std::size_t { 256 };
    auto limit = rlimit {};
    REQUIRE(::getrlimit(RLIMIT_NOFILE, &limit) == 0);
    auto const target = static_cast<rlim_t>(wanted) + static_cast<rlim_t>(Margin);
    if (limit.rlim_cur < target)
    {
        auto raised = limit;
        raised.rlim_cur = std::min(target, limit.rlim_max);
        // macOS refuses a soft limit past OPEN_MAX whatever the hard limit says; the old one then stays.
        if (::setrlimit(RLIMIT_NOFILE, &raised) == 0)
            limit = raised;
    }
    return std::min(wanted, static_cast<std::size_t>(limit.rlim_cur) - Margin);
#endif
}

/// Starts a non-blocking connect of a new socket to 127.0.0.1:@p port, without waiting for it.
/// @return The socket.
[[nodiscard]] RawSocket startConnect(uint16_t port)
{
    auto const socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#ifdef _WIN32
    REQUIRE(socket != INVALID_SOCKET);
    auto nonBlocking = u_long { 1 };
    REQUIRE(::ioctlsocket(socket, FIONBIO, &nonBlocking) == 0);
#else
    REQUIRE(socket >= 0);
    REQUIRE(::fcntl(socket, F_SETFL, ::fcntl(socket, F_GETFL) | O_NONBLOCK) == 0);
#endif
    auto address = sockaddr_in {};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // In progress, done, or refused once the backlog is full: each leaves the socket for the test to close.
    std::ignore = ::connect(socket, reinterpret_cast<sockaddr const*>(&address), sizeof(address));
    return socket;
}

/// Closes @p socket.
void closeSocket(RawSocket socket)
{
#ifdef _WIN32
    ::closesocket(socket);
#else
    ::close(socket);
#endif
}

/// Binds @p socket to 127.0.0.1:0 (REQUIREd).
void bindLoopback(SocketWorld& world, isoline::wasi::sockets::HostTcpSocket& socket)
{
    auto call = world.call();
    auto const bound = socket.bind(call, witV4(127, 0, 0, 1, 0));
    REQUIRE(bound.has_value());
    REQUIRE(bound->has_value());
}

} // namespace

TEST_CASE("SocketMemory.receiveHugeLength")
{
    // The guest asks one read for 2^28 − 1 bytes, its memory large enough to take them: the host reads at
    // most maxReadChunk for it, and holds no more than that while it does.
    constexpr auto Total = std::size_t { 1 } << 20U;
    constexpr auto Huge = (uint32_t { 1 } << 28U) - 1;
    auto const limits = WasiLimits {};
    auto world = SocketWorld { isoline::wasi::testing::loopbackPolicy(), limits };
    auto server = LoopbackServer { world.loop };
    auto& socket = world.give(0);
    REQUIRE(world.connect(socket, witV4(127, 0, 0, 1, server.port)).has_value());
    auto const read = std::make_shared<PeerRead>();
    world.loop.spawn(isoline::wasi::testing::readAllThenReply(server.accept(), read, Total));
    REQUIRE(world.await("grow", { 4096 }) != 0xffff'ffffU);
    REQUIRE(world.await("receive-open", { 0 }) == 0);
    REQUIRE(world.await("send-open", { 0 }) == 0);
    REQUIRE(world.await("close-out") == 0);
    REQUIRE(world.await("send-future") == 0);
    // The peer saw the end and holds its reply before the measurement begins.
    world.turnUntil([&] { return read->ended; });
    world.turnFor(50ms);
    REQUIRE(read->ended);

    auto received = std::size_t { 0 };
    auto largest = std::size_t { 0 };
    auto const scope = AllocationScope {};
    while (true)
    {
        auto const payload = world.await("read", { Huge });
        largest = std::max<std::size_t>(largest, countOf(payload));
        received += countOf(payload);
        if (statusOf(payload) != CopyStatus::Completed)
            break;
    }
    CHECK(received == Total);
    CHECK(largest <= limits.maxReadChunk);
    CHECK(scope.peakBytes() <= 4 * limits.maxReadChunk);
    CHECK(world.await("receive-future") == 0);
}

TEST_CASE("SocketMemory.pendingAcceptsBounded")
{
    // Ten thousand connects to a guest's listener that never reads its accept stream: the host accepts on
    // the guest's demand only, so the connections wait in the kernel's backlog (and are refused past it), and
    // the host holds nothing for them.
    auto limits = WasiLimits {};
    limits.maxListenBacklog = 16;
    auto world = SocketWorld { isoline::wasi::testing::loopbackPolicy(), limits };
    auto& listening = world.give(0);
    bindLoopback(world, listening);
    REQUIRE(world.await("listen", { 0 }) == 0);
    auto const port = static_cast<uint16_t>(world.await("local-port", { 0 }));
    REQUIRE(port != 0);

    auto const count = descriptorBudget(10'000);
    INFO("connects: " << count);
    REQUIRE(count >= 1'000);
    auto clients = std::vector<RawSocket> {};
    clients.reserve(count);
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
        clients.push_back(startConnect(port));
    {
        auto const scope = AllocationScope {};
        world.turnFor(300ms);
        CHECK(world.spy.counts->accepts == 0);
        CHECK(scope.peakBytes() <= std::size_t { 64 } * 1024);
    }
    // The guest takes one: one accept, one connection held.
    CHECK(countOf(world.await("accept", { 1 })) == 1);
    CHECK(world.spy.counts->accepts == 1);
    for (auto const client: clients)
        closeSocket(client);
    REQUIRE(world.await("drop-accepts") == 0);
    world.turnFor(10ms);
}

TEST_CASE("SocketMemory.droppedHandlesUnderStreams")
{
    // Five hundred connected sockets, each with its send and receive streams open, their handles dropped
    // before any byte moves: every stream still runs to its end, each peer sees all the guest sent and the
    // end, and nothing is left behind.
    constexpr auto Sockets = std::size_t { 500 };
    constexpr auto Bytes = std::size_t { 4096 };
    REQUIRE(descriptorBudget(2 * Sockets) >= 2 * Sockets);
    auto world = SocketWorld {};
    auto server = LoopbackServer { world.loop, 64 };
    auto peers = std::vector<std::shared_ptr<PeerRead>> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, Sockets))
    {
        auto& socket = world.give(0);
        REQUIRE(world.connect(socket, witV4(127, 0, 0, 1, server.port)).has_value());
        peers.push_back(std::make_shared<PeerRead>());
        world.loop.spawn(isoline::wasi::testing::readAllThenReply(server.accept(), peers.back(), Bytes));
        REQUIRE(world.await("receive-open", { 0 }) == 0);
        REQUIRE(world.await("send-open", { 0 }) == 0);
        REQUIRE(world.await("drop-socket", { 0 }) == 0);
        REQUIRE(world.await("stash", { static_cast<uint32_t>(index) }) == 0);
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, Sockets))
    {
        REQUIRE(world.await("unstash", { static_cast<uint32_t>(index) }) == 0);
        CHECK(world.await("send-pattern", { static_cast<uint32_t>(Bytes) }) == Bytes);
        REQUIRE(world.await("close-out") == 0);
        CHECK(world.await("send-future") == 0);
        CHECK(world.await("read-all", { 16384 }) == Bytes);
        CHECK(world.await("receive-future") == 0);
        REQUIRE(world.await("drop-in") == 0);
    }
    auto const sum = patternSum(Bytes);
    CHECK(world.await("sum") == static_cast<uint32_t>(Sockets * sum));
    world.turnUntil([&] { return std::ranges::all_of(peers, [](auto const& peer) { return peer->ended; }); });
    auto const complete = std::ranges::count_if(
        peers, [sum](auto const& peer) { return peer->ended && peer->bytes == Bytes && peer->sum == sum; });
    CHECK(std::cmp_equal(complete, Sockets));
}
