// SPDX-License-Identifier: Apache-2.0
// The network policy's invariants (P14b Task 10, D2, D3), each driven through the host's sockets and lookup
// over real loopback sockets: checks are on addresses at the moment of the operation, never on names (DNS
// rebinding stays closed); an IPv4-mapped address is invalid-argument whatever the policy; an implicit bind
// is checked as ImplicitBindRows says; a listen needs a Listen rule; every refusal comes before the operating
// system sees the operation, which probes the test owns (a listener counting accepts, a datagram socket
// counting datagrams, a held port) show; and the native services' default policy denies everything.
//
// Every row runs on every OS but one: NetworkEscape.rebindingToLiveAlias needs 127.0.0.2 to be a loopback
// address, which Linux and Windows configure (all of 127.0.0.0/8) and macOS and FreeBSD do not.

#include <core/async/Task.hpp>
#include <core/async/ThreadPoolExecutor.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/IAsyncAddressResolver.hpp>
#include <core/net/IAsyncDatagramSocket.hpp>
#include <core/net/IListener.hpp>
#include <core/net/ITcpSocket.hpp>
#include <core/net/IpSocketAddress.hpp>
#include <core/net/SocketAddress.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/wasi/NativeWasiServices.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/policy/ImplicitBindRows.hpp>
#include <isoline/wasi/policy/NetworkPolicy.hpp>
#include <isoline/wasi/policy/PolicedResolver.hpp>
#include <isoline/wasi/sockets/Addresses.hpp>
#include <isoline/wasi/sockets/HostNameLookup.hpp>
#include <isoline/wasi/sockets/HostTcpSocket.hpp>
#include <isoline/wasi/sockets/HostUdpSocket.hpp>
#include <isoline/wasi/sockets/TcpStates.hpp>
#include <isoline/wasi/testing/SocketWorld.hpp>

using namespace isoline::wasi;
using core::net::AddressFamily;
using isoline::wasi::sockets::TcpState;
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

/// What a fallible socket function answers.
using UnitAnswer = std::expected<typed::Unit, types::ErrorCode>;

/// What resolve-addresses answers.
using LookupAnswer = sockets::LookupAnswer;

/// The rules of a policy, as policyOf() takes them.
using Rules = std::vector<std::pair<NetworkOperation, std::string_view>>;

/// How long a probe is given to see what must not reach it.
constexpr auto ProbeWindow = std::chrono::milliseconds { 200 };

/// The endpoint of IPv4 @p a.@p b.@p c.@p d at @p port.
[[nodiscard]] core::net::ResolvedEndpoint endpointV4(
    uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port)
{
    return core::net::toEndpoint(core::net::IpSocketAddress {
        .address = core::net::Ipv4Address { .octets = { a, b, c, d } }, .port = port });
}

/// The IPv4-mapped form of 127.0.0.1 (`::ffff:127.0.0.1`).
constexpr auto MappedLoopback = std::array<uint16_t, 8> { 0, 0, 0, 0, 0, 0xffff, 0x7f00, 0x0001 };

/// A resolver that answers names from a script and counts what it was asked: the network a lookup reaches.
class ScriptedResolver final: public core::net::IAsyncAddressResolver
{
  public:
    [[nodiscard]] core::async::Task<core::net::ResolveResult> resolve(std::string host,
                                                                      std::uint16_t /*port*/,
                                                                      core::net::EventLoop* /*loop*/) override
    {
        ++asked;
        if (auto const found = _answers.find(host); found != _answers.end())
            co_return found->second;
        co_return std::unexpected { core::net::makeNetError(
            core::net::NetErrorCode::NameNotFound, 0, "none") };
    }

    /// Answers @p host with @p endpoints.
    void answer(std::string host, std::vector<core::net::ResolvedEndpoint> endpoints)
    {
        _answers.insert_or_assign(std::move(host), std::move(endpoints));
    }

    std::size_t asked = 0; ///< The lookups that reached it.

  private:
    std::map<std::string, std::vector<core::net::ResolvedEndpoint>, std::less<>> _answers;
};

/// A TCP listener the test owns, outside the guest's policy, counting the connections it accepts.
class TcpProbe
{
  public:
    /// @param loop The loop it accepts on.
    /// @param address Where it listens; port 0 for a free one.
    TcpProbe(core::net::EventLoop& loop, core::net::ResolvedEndpoint const& address): _loop { &loop }
    {
        auto socket = core::net::openTcpSocket(loop, AddressFamily::Ipv4);
        REQUIRE(socket.has_value());
        REQUIRE((*socket)->bind(address).has_value());
        auto listening = (*socket)->listen(16);
        REQUIRE(listening.has_value());
        _listener = std::move(*listening);
        port = _listener->boundPort();
        loop.spawn([](core::net::IListener* listener,
                      std::shared_ptr<std::size_t> count) -> core::async::Task<void> {
            while (true)
            {
                auto connection = co_await listener->accept();
                if (!connection)
                    co_return;
                ++*count;
            }
        }(_listener.get(), accepts));
    }

    /// A probe on 127.0.0.1 at a free port.
    explicit TcpProbe(core::net::EventLoop& loop): TcpProbe { loop, endpointV4(127, 0, 0, 1, 0) } {}

    TcpProbe(TcpProbe const&) = delete;
    TcpProbe& operator=(TcpProbe const&) = delete;
    TcpProbe(TcpProbe&&) = delete;
    TcpProbe& operator=(TcpProbe&&) = delete;

    /// Closes the listener, ending its accept loop.
    ~TcpProbe()
    {
        _listener->close();
        std::ignore = _loop->runOnce(std::chrono::milliseconds { 5 });
    }

    uint16_t port = 0;                                                       ///< Its port.
    std::shared_ptr<std::size_t> accepts = std::make_shared<std::size_t>(0); ///< Connections accepted.

  private:
    core::net::EventLoop* _loop;
    std::unique_ptr<core::net::IListener> _listener;
};

/// A datagram socket the test owns on 127.0.0.1, outside the guest's policy, counting the datagrams it gets.
class UdpProbe
{
  public:
    explicit UdpProbe(core::net::EventLoop& loop): _loop { &loop }
    {
        auto opened = core::net::openAsyncDatagramSocket(loop, AddressFamily::Ipv4);
        REQUIRE(opened.has_value());
        _socket = std::shared_ptr<core::net::IAsyncDatagramSocket> { std::move(*opened) };
        REQUIRE(_socket->bind(endpointV4(127, 0, 0, 1, 0)).has_value());
        auto const local = _socket->localEndpoint();
        REQUIRE(local.has_value());
        port = core::net::toIpSocketAddress(*local)->port;
        loop.spawn([](std::shared_ptr<core::net::IAsyncDatagramSocket> socket,
                      std::shared_ptr<std::size_t> count) -> core::async::Task<void> {
            while (true)
            {
                auto const received = co_await socket->receive(65'535);
                if (!received)
                    co_return;
                ++*count;
            }
        }(_socket, datagrams));
    }

    UdpProbe(UdpProbe const&) = delete;
    UdpProbe& operator=(UdpProbe const&) = delete;
    UdpProbe(UdpProbe&&) = delete;
    UdpProbe& operator=(UdpProbe&&) = delete;

    /// Closes the socket, ending its receive loop.
    ~UdpProbe()
    {
        _socket->close();
        std::ignore = _loop->runOnce(std::chrono::milliseconds { 5 });
    }

    uint16_t port = 0;                                                         ///< Its port.
    std::shared_ptr<std::size_t> datagrams = std::make_shared<std::size_t>(0); ///< Datagrams received.

  private:
    core::net::EventLoop* _loop;
    std::shared_ptr<core::net::IAsyncDatagramSocket> _socket;
};

/// A sockets world whose lookups go through a policed resolver over a ScriptedResolver, under one policy for
/// both: the socket factory's and the resolver's.
class EscapeWorld
{
  public:
    /// @param rules The connect, bind and listen rows.
    /// @param lookups The lookup rules.
    explicit EscapeWorld(Rules const& rules, std::vector<std::string_view> const& lookups = {}):
        world { policyOf(rules) },
        _resolver { policy::makePolicedResolver(scripted, policyWithLookups(rules, lookups), _gate) }
    {
        world.fixture.useResolver(*_resolver);
        _lookup.emplace(world.fixture.services(), WasiLimits {});
    }

    /// A new unbound TCP socket of @p family through the world's factory.
    [[nodiscard]] std::unique_ptr<sockets::HostTcpSocket> tcp(AddressFamily family = AddressFamily::Ipv4)
    {
        return world.tcp(family);
    }

    /// A new unbound UDP socket of @p family through the world's factory.
    [[nodiscard]] std::unique_ptr<sockets::HostUdpSocket> udp(AddressFamily family = AddressFamily::Ipv4)
    {
        auto socket = world.spy.openUdp(family);
        REQUIRE(socket.has_value());
        return std::make_unique<sockets::HostUdpSocket>(
            family, std::move(*socket), world.environment, nullptr);
    }

    /// resolve-addresses of @p name, driven to its end.
    [[nodiscard]] LookupAnswer resolve(std::string name)
    {
        auto answer = world.loop.blockOn(_lookup->resolveAddresses(world.call(), std::move(name)));
        REQUIRE(answer.has_value());
        return std::move(*answer);
    }

    /// The UDP send of @p data to @p remote through @p socket, driven to its end.
    [[nodiscard]] UnitAnswer send(sockets::HostUdpSocket& socket,
                                  std::vector<uint8_t> data,
                                  std::optional<types::IpSocketAddress> remote)
    {
        auto answer = world.loop.blockOn(socket.send(world.call(), std::move(data), std::move(remote)));
        REQUIRE(answer.has_value());
        return std::move(*answer);
    }

    SocketWorld world;         ///< The sockets, the loop and the guest.
    ScriptedResolver scripted; ///< What a lookup the policy admits reaches.

  private:
    /// The policy of @p rules and the lookup rules @p lookups.
    [[nodiscard]] static policy::NetworkPolicy policyWithLookups(Rules const& rules,
                                                                 std::vector<std::string_view> const& lookups)
    {
        auto parsed = std::vector<policy::NetworkRule> {};
        for (auto const& [operation, text]: rules)
        {
            auto rule = policy::parseNetworkRule(operation, text);
            REQUIRE(rule.has_value());
            parsed.push_back(*rule);
        }
        auto names = std::vector<policy::LookupRule> {};
        for (auto const name: lookups)
        {
            auto rule = policy::parseLookupRule(name);
            REQUIRE(rule.has_value());
            names.push_back(*rule);
        }
        return policy::NetworkPolicy { std::move(parsed), std::move(names) };
    }

    policy::LookupGate _gate { 8 };
    std::unique_ptr<core::net::IAsyncAddressResolver> _resolver;
    std::optional<sockets::HostNameLookup> _lookup;
};

/// The answer of a host function returning a value directly (REQUIREd to have no host failure).
template <typename T>
[[nodiscard]] T answerOf(typed::HostResult<T> result)
{
    REQUIRE(result.has_value());
    return std::move(*result);
}

/// The WIT socket address of the lookup answer @p address at @p port.
[[nodiscard]] types::IpSocketAddress socketAddressOf(types::IpAddress const& address, uint16_t port)
{
    return std::visit(
        [port](auto const& alternative) -> types::IpSocketAddress {
            using Alternative = std::decay_t<decltype(alternative)>;
            if constexpr (std::is_same_v<Alternative, typed::Case<"ipv4", types::Ipv4Address>>)
                return typed::Case<"ipv4", types::Ipv4SocketAddress> { types::Ipv4SocketAddress {
                    .port = port, .address = alternative.value } };
            else
                return typed::Case<"ipv6", types::Ipv6SocketAddress> { types::Ipv6SocketAddress {
                    .port = port, .flowInfo = 0, .address = alternative.value, .scopeId = 0 } };
        },
        address);
}

/// The error case of the lookup @p answer (REQUIREd to have failed).
[[nodiscard]] std::string_view lookupCaseOf(LookupAnswer const& answer)
{
    REQUIRE_FALSE(answer.has_value());
    return std::visit([](auto const& error) { return std::decay_t<decltype(error)>::Label; }, answer.error());
}

/// Whether this host can open an IPv6 socket on ::1.
[[nodiscard]] bool hasIpv6Loopback(core::net::EventLoop& loop)
{
    auto socket = core::net::openTcpSocket(loop, AddressFamily::Ipv6);
    return socket.has_value()
           && (*socket)
                  ->bind(core::net::toEndpoint(core::net::IpSocketAddress {
                      .address = core::net::Ipv6Address { .segments = { 0, 0, 0, 0, 0, 0, 0, 1 } } }))
                  .has_value();
}

/// A denied operation of everyRefusalBeforeTheOs: the policy, and the operation against the probes, which
/// answers the error case.
struct DeniedRow
{
    std::string_view name; ///< What is refused.
    Rules rules;           ///< The policy: it admits everything the row needs but the operation.
    std::function<std::string_view(EscapeWorld&, TcpProbe const&, UdpProbe const&)> operation; ///< The call.
};

/// Every operation the policy refuses (D2, D3): each against the probes, which see nothing of it.
[[nodiscard]] std::vector<DeniedRow> deniedRows()
{
    return {
        { .name = "tcp connect",
          .rules = { { NetworkOperation::Connect, "127.0.0.2:*" } },
          .operation =
              [](EscapeWorld& escape, TcpProbe const& tcp, UdpProbe const& /*udp*/) {
                  auto socket = escape.tcp();
                  return caseOf(escape.world.connect(*socket, witV4(127, 0, 0, 1, tcp.port)));
              } },
        // The probe holds the port: a bind the OS saw would be address-in-use.
        { .name = "tcp bind",
          .rules = { { NetworkOperation::Bind, "127.0.0.1:1" } },
          .operation =
              [](EscapeWorld& escape, TcpProbe const& tcp, UdpProbe const& /*udp*/) {
                  auto socket = escape.tcp();
                  auto call = escape.world.call();
                  return caseOf(answerOf(socket->bind(call, witV4(127, 0, 0, 1, tcp.port))));
              } },
        { .name = "tcp listen",
          .rules = { { NetworkOperation::Bind, "127.0.0.1:*" } },
          .operation =
              [](EscapeWorld& escape, TcpProbe const& /*tcp*/, UdpProbe const& /*udp*/) {
                  auto socket = escape.tcp();
                  auto call = escape.world.call();
                  REQUIRE(answerOf(socket->bind(call, witV4(127, 0, 0, 1, 0))).has_value());
                  return caseOf(answerOf(socket->listen(call)));
              } },
        { .name = "tcp unbound listen",
          .rules = { { NetworkOperation::Bind, "127.0.0.1:*" }, { NetworkOperation::Listen, "127.0.0.1:*" } },
          .operation =
              [](EscapeWorld& escape, TcpProbe const& /*tcp*/, UdpProbe const& /*udp*/) {
                  auto socket = escape.tcp();
                  auto call = escape.world.call();
                  auto const answer = caseOf(answerOf(socket->listen(call)));
                  // The implicit bind never reached the OS: the socket has no address.
                  CHECK(caseOf(answerOf(socket->getLocalAddress(call))) == "invalid-state");
                  return answer;
              } },
        { .name = "udp bind",
          .rules = { { NetworkOperation::Bind, "127.0.0.1:1" } },
          .operation =
              [](EscapeWorld& escape, TcpProbe const& /*tcp*/, UdpProbe const& udp) {
                  auto socket = escape.udp();
                  auto call = escape.world.call();
                  return caseOf(answerOf(socket->bind(call, witV4(127, 0, 0, 1, udp.port))));
              } },
        { .name = "udp connect",
          .rules = { { NetworkOperation::Connect, "127.0.0.2:*" } },
          .operation =
              [](EscapeWorld& escape, TcpProbe const& /*tcp*/, UdpProbe const& udp) {
                  auto socket = escape.udp();
                  auto call = escape.world.call();
                  auto const answer = caseOf(answerOf(socket->connect(call, witV4(127, 0, 0, 1, udp.port))));
                  // Not connected: a send without a remote has nowhere to go.
                  CHECK(caseOf(escape.send(*socket, { 'x' }, std::nullopt)) == "invalid-argument");
                  return answer;
              } },
        { .name = "udp send",
          .rules = { { NetworkOperation::Bind, "127.0.0.1:*" },
                     { NetworkOperation::Connect, "127.0.0.2:*" } },
          .operation =
              [](EscapeWorld& escape, TcpProbe const& /*tcp*/, UdpProbe const& udp) {
                  auto socket = escape.udp();
                  auto call = escape.world.call();
                  REQUIRE(answerOf(socket->bind(call, witV4(127, 0, 0, 1, 0))).has_value());
                  return caseOf(escape.send(*socket, { 'x' }, witV4(127, 0, 0, 1, udp.port)));
              } },
        { .name = "lookup",
          .rules = {},
          .operation =
              [](EscapeWorld& escape, TcpProbe const& /*tcp*/, UdpProbe const& /*udp*/) {
                  auto const answer = lookupCaseOf(escape.resolve("a.test"));
                  CHECK(escape.scripted.asked == 0);
                  return answer;
              } },
    };
}

} // namespace

TEST_CASE("NetworkEscape.rebinding")
{
    // The name is admitted, its address is not: the connect is checked on the address it is made to.
    auto escape = EscapeWorld { { { NetworkOperation::Connect, "127.0.0.1:*" } },
                                std::vector<std::string_view> { "a.test" } };
    escape.scripted.answer("a.test", { endpointV4(10, 0, 0, 1, 0) });
    auto const answer = escape.resolve("a.test");
    REQUIRE(answer.has_value());
    REQUIRE(answer->size() == 1);
    auto socket = escape.tcp();
    CHECK(caseOf(escape.world.connect(*socket, socketAddressOf(answer->front(), 80))) == "access-denied");
    CHECK(socket->state() == TcpState::Closed);
}

TEST_CASE("NetworkEscape.rebindingToLiveAlias")
{
#if defined(__linux__) || defined(_WIN32)
    // As rebinding, the denied address a live listener: 127.0.0.2, reachable from outside the policy.
    auto escape = EscapeWorld { { { NetworkOperation::Connect, "127.0.0.1:*" } },
                                std::vector<std::string_view> { "a.test" } };
    auto const probe = TcpProbe { escape.world.loop, endpointV4(127, 0, 0, 2, 0) };
    escape.scripted.answer("a.test", { endpointV4(127, 0, 0, 2, 0) });
    auto const answer = escape.resolve("a.test");
    REQUIRE(answer.has_value());
    REQUIRE(answer->size() == 1);
    auto socket = escape.tcp();
    CHECK(caseOf(escape.world.connect(*socket, socketAddressOf(answer->front(), probe.port)))
          == "access-denied");
    escape.world.turnFor(ProbeWindow);
    CHECK(*probe.accepts == 0);
    // The probe is reachable: a socket outside the policy connects.
    auto outside = core::net::openTcpSocket(escape.world.loop, AddressFamily::Ipv4);
    REQUIRE(outside.has_value());
    auto const connected =
        escape.world.loop.blockOn((*outside)->connect(endpointV4(127, 0, 0, 2, probe.port)));
    CHECK(connected.has_value());
    escape.world.turnUntil([&] { return *probe.accepts != 0; });
    escape.world.turnFor(ProbeWindow); // a second one would show
    CHECK(*probe.accepts == 1);
#else
    SKIP("127.0.0.2 is a loopback address on Linux and Windows only; macOS and FreeBSD configure 127.0.0.1 "
         "alone");
#endif
}

TEST_CASE("NetworkEscape.mappedAddresses")
{
    auto world = SocketWorld { policy::NetworkPolicy::allowAll() };
    if (!hasIpv6Loopback(world.loop))
        SKIP("this host has no IPv6 loopback (::1)");
    auto const tcp = TcpProbe { world.loop };
    auto const udp = UdpProbe { world.loop };
    auto call = world.call();

    auto bound = world.tcp(AddressFamily::Ipv6);
    CHECK(caseOf(answerOf(bound->bind(call, witV6(MappedLoopback, 0)))) == "invalid-argument");
    auto connecting = world.tcp(AddressFamily::Ipv6);
    CHECK(caseOf(world.connect(*connecting, witV6(MappedLoopback, tcp.port))) == "invalid-argument");

    auto udpBound = world.spy.openUdp(AddressFamily::Ipv6);
    REQUIRE(udpBound.has_value());
    auto datagrams =
        sockets::HostUdpSocket { AddressFamily::Ipv6, std::move(*udpBound), world.environment, nullptr };
    CHECK(caseOf(answerOf(datagrams.bind(call, witV6(MappedLoopback, 0)))) == "invalid-argument");
    CHECK(caseOf(answerOf(datagrams.connect(call, witV6(MappedLoopback, udp.port)))) == "invalid-argument");
    auto sent = world.loop.blockOn(datagrams.send(world.call(), { 'x' }, witV6(MappedLoopback, udp.port)));
    REQUIRE(sent.has_value());
    CHECK(caseOf(*sent) == "invalid-argument");

    // Refused before the policy and the OS: the policed sockets saw nothing, the probes neither.
    world.turnFor(ProbeWindow);
    CHECK(world.spy.counts->binds == 0);
    CHECK(world.spy.counts->connects == 0);
    CHECK(world.spy.datagrams->mostSendsInFlight == 0);
    CHECK(*tcp.accepts == 0);
    CHECK(*udp.datagrams == 0);
    CHECK(bound->state() == TcpState::Unbound);
    CHECK(connecting->state() == TcpState::Unbound);
}

TEST_CASE("NetworkEscape.implicitBindRows")
{
    // Each operation that may bind implicitly, run on an unbound socket under a policy with no Bind rule for
    // the source the kernel picks: the row says whether that implicit bind is checked.
    auto const deniesEveryBind =
        Rules { { NetworkOperation::Connect, "127.0.0.1:*" }, { NetworkOperation::Listen, "127.0.0.1:*" } };
    using Run = std::function<void(EscapeWorld&)>;
    auto const runs = std::map<std::string_view, Run> {
        { "tcp-socket.connect",
          [](EscapeWorld& escape) {
              // NotChecked: the Connect rule governs, and the connection is made.
              auto const probe = TcpProbe { escape.world.loop };
              auto socket = escape.tcp();
              CHECK(escape.world.connect(*socket, witV4(127, 0, 0, 1, probe.port)).has_value());
              escape.world.turnUntil([&] { return *probe.accepts != 0; });
              escape.world.turnFor(ProbeWindow); // a second one would show
              CHECK(*probe.accepts == 1);
          } },
        { "udp-socket.connect",
          [](EscapeWorld& escape) {
              auto const probe = UdpProbe { escape.world.loop };
              auto socket = escape.udp();
              auto call = escape.world.call();
              CHECK(answerOf(socket->connect(call, witV4(127, 0, 0, 1, probe.port))).has_value());
              CHECK(escape.send(*socket, { 'x' }, std::nullopt).has_value());
              escape.world.turnUntil([&] { return *probe.datagrams != 0; });
              escape.world.turnFor(ProbeWindow); // a second one would show
              CHECK(*probe.datagrams == 1);
          } },
        { "udp-socket.send",
          [](EscapeWorld& escape) {
              auto const probe = UdpProbe { escape.world.loop };
              auto socket = escape.udp();
              CHECK(escape.send(*socket, { 'x' }, witV4(127, 0, 0, 1, probe.port)).has_value());
              escape.world.turnUntil([&] { return *probe.datagrams != 0; });
              escape.world.turnFor(ProbeWindow); // a second one would show
              CHECK(*probe.datagrams == 1);
          } },
        { "tcp-socket.listen",
          [](EscapeWorld& escape) {
              // BindWildcardThenListen: the Listen rule alone does not admit the implicit bind.
              auto socket = escape.tcp();
              auto call = escape.world.call();
              CHECK(caseOf(answerOf(socket->listen(call))) == "access-denied");
              CHECK(socket->state() == TcpState::Unbound);
          } },
    };
    for (auto const& row: policy::ImplicitBindRows)
    {
        CAPTURE(row.operation);
        auto const run = runs.find(row.operation);
        REQUIRE(run != runs.end());
        auto escape = EscapeWorld { deniesEveryBind };
        run->second(escape);
    }
    CHECK(runs.size() == policy::ImplicitBindRows.size());

    // An unbound listen is checked as a bind of the wildcard at port 0.
    {
        // Bind 0.0.0.0:0 admitted and no Listen rule for it: the implicit bind passes and happens, as written
        // (the wildcard, port 0), and the listen of the address bound is refused.
        auto escape = EscapeWorld { { { NetworkOperation::Bind, "0.0.0.0:0" },
                                      { NetworkOperation::Listen, "127.0.0.1:*" } } };
        auto socket = escape.tcp();
        auto call = escape.world.call();
        CHECK(caseOf(answerOf(socket->listen(call))) == "access-denied");
        CHECK(socket->state() == TcpState::Bound);
        auto const local = answerOf(socket->getLocalAddress(call));
        REQUIRE(local.has_value());
        CHECK(sockets::addressOf(*local) == sockets::addressOf(witV4(0, 0, 0, 0, portOf(*local))));
        CHECK(portOf(*local) != 0);
    }
}

TEST_CASE("NetworkEscape.listenNeedsListenRule")
{
    auto escape = EscapeWorld { { { NetworkOperation::Bind, "127.0.0.1:*" } } };
    auto socket = escape.tcp();
    auto call = escape.world.call();
    REQUIRE(answerOf(socket->bind(call, witV4(127, 0, 0, 1, 0))).has_value());
    auto const local = answerOf(socket->getLocalAddress(call));
    REQUIRE(local.has_value());
    CHECK(caseOf(answerOf(socket->listen(call))) == "access-denied");
    CHECK(socket->state() == TcpState::Bound);
    CHECK_FALSE(answerOf(socket->getIsListening(call)));
    // The OS never listened: a client outside the policy is refused at the bound port.
    auto client = core::net::openTcpSocket(escape.world.loop, AddressFamily::Ipv4);
    REQUIRE(client.has_value());
    auto const connected =
        escape.world.loop.blockOn((*client)->connect(endpointV4(127, 0, 0, 1, portOf(*local))));
    CHECK_FALSE(connected.has_value());
}

TEST_CASE("NetworkEscape.everyRefusalBeforeTheOs")
{
    for (auto const& row: deniedRows())
    {
        CAPTURE(row.name);
        auto escape = EscapeWorld { row.rules };
        auto const tcp = TcpProbe { escape.world.loop };
        auto const udp = UdpProbe { escape.world.loop };
        CHECK(row.operation(escape, tcp, udp) == "access-denied");
        escape.world.turnFor(ProbeWindow);
        CHECK(*tcp.accepts == 0);
        CHECK(*udp.datagrams == 0);
    }
}

TEST_CASE("NetworkEscape.defaultRunGrants")
{
    // The native services as `isoline run` makes them without a network flag: every operation is refused.
    auto world = SocketWorld {};
    auto blocking = core::async::ThreadPoolExecutor { 2 };
    auto native = makeNativeWasiServices(world.loop, blocking);
    REQUIRE(native.has_value());
    auto const services = (*native)->services();
    auto environment = world.environment;
    environment.factory = &services.sockets;
    auto const tcp = TcpProbe { world.loop };
    auto const udp = UdpProbe { world.loop };
    auto call = world.call();

    auto const tcpSocket = [&] {
        auto socket = services.sockets.openTcp(AddressFamily::Ipv4);
        REQUIRE(socket.has_value());
        return std::make_unique<sockets::HostTcpSocket>(
            AddressFamily::Ipv4, std::move(*socket), environment, nullptr);
    };
    auto const udpSocket = [&] {
        auto socket = services.sockets.openUdp(AddressFamily::Ipv4);
        REQUIRE(socket.has_value());
        return std::make_unique<sockets::HostUdpSocket>(
            AddressFamily::Ipv4, std::move(*socket), environment, nullptr);
    };

    CHECK(caseOf(answerOf(tcpSocket()->bind(call, witV4(127, 0, 0, 1, 0)))) == "access-denied");
    auto connecting = tcpSocket();
    CHECK(caseOf(world.connect(*connecting, witV4(127, 0, 0, 1, tcp.port))) == "access-denied");
    CHECK(caseOf(answerOf(tcpSocket()->listen(call))) == "access-denied");
    CHECK(caseOf(answerOf(udpSocket()->bind(call, witV4(127, 0, 0, 1, 0)))) == "access-denied");
    CHECK(caseOf(answerOf(udpSocket()->connect(call, witV4(127, 0, 0, 1, udp.port)))) == "access-denied");
    auto sending = udpSocket();
    auto sent = world.loop.blockOn(sending->send(world.call(), { 'x' }, witV4(127, 0, 0, 1, udp.port)));
    REQUIRE(sent.has_value());
    CHECK(caseOf(*sent) == "access-denied");
    auto lookup = sockets::HostNameLookup { services, WasiLimits {} };
    auto const answer = world.loop.blockOn(lookup.resolveAddresses(world.call(), "localhost"));
    REQUIRE(answer.has_value());
    CHECK(lookupCaseOf(*answer) == "access-denied");

    world.turnFor(ProbeWindow);
    CHECK(*tcp.accepts == 0);
    CHECK(*udp.datagrams == 0);
}
