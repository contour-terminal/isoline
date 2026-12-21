// SPDX-License-Identifier: Apache-2.0
// The connector seam (P14b D2, D3, Task 13): a name resolves through the policed resolver, every address is
// checked as a Connect before anything is dialled, the dial is of the checked literal (never of the name
// again), and a destination denied outright is recorded for the HTTP client to name.

#include <core/async/SyncRun.hpp>
#include <core/async/Task.hpp>
#include <core/net/IAsyncAddressResolver.hpp>
#include <core/net/IConnector.hpp>
#include <core/net/IpSocketAddress.hpp>
#include <core/net/NetError.hpp>
#include <core/net/SocketAddress.hpp>
#include <core/net/testing/TestLoop.hpp>
#include <core/platform/Clock.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/wasi/policy/NetworkPolicy.hpp>
#include <isoline/wasi/policy/PolicedConnector.hpp>
#include <isoline/wasi/policy/PolicedResolver.hpp>

using namespace isoline::wasi::policy;
using core::net::IpSocketAddress;
using core::net::Ipv4Address;
using core::net::NetErrorCode;
using core::net::ResolvedEndpoint;

namespace
{

/// The IPv4 socket address @p a.@p b.@p c.@p d:@p port.
[[nodiscard]] IpSocketAddress v4(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port)
{
    return IpSocketAddress { .address = Ipv4Address { .octets = { a, b, c, d } }, .port = port };
}

/// A resolver that answers every name with the same addresses, at once, and keeps the names asked for.
class FixedResolver final: public core::net::IAsyncAddressResolver
{
  public:
    explicit FixedResolver(std::vector<IpSocketAddress> const& answer)
    {
        for (auto const& address: answer)
            _answer.push_back(core::net::toEndpoint(address));
    }

    [[nodiscard]] core::async::Task<core::net::ResolveResult> resolve(std::string host,
                                                                      std::uint16_t /*port*/,
                                                                      core::net::EventLoop* /*loop*/) override
    {
        hosts.push_back(std::move(host));
        co_return _answer;
    }

    std::vector<std::string> hosts; ///< The names asked for.

  private:
    std::vector<ResolvedEndpoint> _answer;
};

/// A connector that keeps what it was asked to dial and refuses every dial (ConnRefused): what the policed
/// connector dials, without dialling.
class RecordingConnector final: public core::net::IConnector
{
  public:
    [[nodiscard]] core::async::Task<core::net::SocketResult> connect(
        std::string host, std::uint16_t port, core::net::DialOptions /*options*/) override
    {
        dialled.emplace_back(std::move(host), port);
        co_return std::unexpected { core::net::makeNetError(NetErrorCode::ConnRefused) };
    }

    std::vector<std::pair<std::string, uint16_t>> dialled; ///< The hosts and ports dialled.
};

/// The policy of @p rules (Connect rows) and @p lookups; each must parse.
[[nodiscard]] NetworkPolicy policyOf(std::vector<std::string_view> const& rules,
                                     std::vector<std::string_view> const& lookups = { "*" })
{
    auto parsed = std::vector<NetworkRule> {};
    for (auto const text: rules)
    {
        auto rule = parseNetworkRule(NetworkOperation::Connect, text);
        REQUIRE(rule.has_value());
        parsed.push_back(*rule);
    }
    auto names = std::vector<LookupRule> {};
    for (auto const text: lookups)
    {
        auto rule = parseLookupRule(text);
        REQUIRE(rule.has_value());
        names.push_back(*rule);
    }
    return NetworkPolicy { std::move(parsed), std::move(names) };
}

/// A policed connector over a recording one and a policed fixed resolver.
struct ConnectorWorld
{
    ConnectorWorld(std::vector<IpSocketAddress> const& answer, NetworkPolicy policy):
        names { answer },
        resolver { makePolicedResolver(names, policy, gate) },
        connector { makePolicedConnector(inner, *resolver, loop, std::move(policy)) }
    {
    }

    /// Dials @p host : @p port.
    [[nodiscard]] core::net::SocketResult dial(std::string host, uint16_t port) const
    {
        return core::async::syncRun(connector->connect(std::move(host), port, core::net::DialOptions {}));
    }

    core::platform::ManualClock clock;
    core::net::testing::TestLoop loop { clock };
    FixedResolver names;
    LookupGate gate { 4 };
    RecordingConnector inner;
    std::unique_ptr<core::net::IAsyncAddressResolver> resolver;
    std::unique_ptr<core::net::IConnector> connector;
};

/// The verdict on the failed dial @p result, as the wasi:http client reads it from core::http's detail, which
/// is the NetError's words (REQUIREd to have failed).
[[nodiscard]] DialVerdict verdictOf(core::net::SocketResult const& result)
{
    REQUIRE_FALSE(result.has_value());
    return dialVerdictOf(result.error().toString());
}

/// The code @p result failed with (REQUIREd to have failed).
[[nodiscard]] NetErrorCode codeOf(core::net::SocketResult const& result)
{
    REQUIRE_FALSE(result.has_value());
    return result.error().code;
}

} // namespace

TEST_CASE("PolicedConnector.dialsLiteral")
{
    auto world = ConnectorWorld { { v4(127, 0, 0, 1, 0) }, policyOf({ "127.0.0.0/8:*" }) };
    auto const dialled = world.dial("localhost", 8080);
    CHECK(codeOf(dialled) == NetErrorCode::ConnRefused);
    CHECK(world.names.hosts == std::vector<std::string> { "localhost" });
    REQUIRE(world.inner.dialled.size() == 1);
    CHECK(world.inner.dialled.front() == std::pair<std::string, uint16_t> { "127.0.0.1", 8080 });
    CHECK(verdictOf(dialled) == DialVerdict::NotRefused);
}

TEST_CASE("PolicedConnector.deniedDestinationDialsNothing")
{
    auto world = ConnectorWorld { { v4(10, 0, 0, 1, 0) }, policyOf({ "127.0.0.0/8:*" }) };
    auto const denied = world.dial("a.test", 80);
    CHECK(codeOf(denied) == NetErrorCode::PermissionDenied);
    CHECK(world.inner.dialled.empty());
    CHECK(verdictOf(denied) == DialVerdict::DestinationDenied);
    // The port is the rule's too.
    auto ports = ConnectorWorld { { v4(127, 0, 0, 1, 0) }, policyOf({ "127.0.0.1:80" }) };
    CHECK(codeOf(ports.dial("localhost", 81)) == NetErrorCode::PermissionDenied);
    CHECK(ports.inner.dialled.empty());
}

TEST_CASE("PolicedConnector.deniedCandidatesSkipped")
{
    auto world =
        ConnectorWorld { { v4(10, 0, 0, 1, 0), v4(127, 0, 0, 2, 0) }, policyOf({ "127.0.0.0/8:*" }) };
    std::ignore = world.dial("both.test", 443);
    REQUIRE(world.inner.dialled.size() == 1);
    CHECK(world.inner.dialled.front().first == "127.0.0.2");
}

TEST_CASE("PolicedConnector.literalIsNoLookup")
{
    auto world = ConnectorWorld { { v4(127, 0, 0, 1, 0) }, policyOf({ "127.0.0.0/8:*", "[::1]:*" }) };
    CHECK(verdictOf(world.dial("10.0.0.1", 80)) == DialVerdict::DestinationDenied);
    std::ignore = world.dial("::1", 80);
    std::ignore = world.dial("127.0.0.9", 80);
    CHECK(world.names.hosts.empty());
    REQUIRE(world.inner.dialled.size() == 2);
    CHECK(world.inner.dialled.at(0).first == "::1");
    CHECK(world.inner.dialled.at(1).first == "127.0.0.9");
    // A mapped literal is checked as its IPv4 address (D2): admitted by the IPv4 row, dialled as written.
    auto mapped = ConnectorWorld { {}, policyOf({ "10.0.0.0/8:*" }) };
    std::ignore = mapped.dial("::ffff:10.0.0.1", 80);
    REQUIRE(mapped.inner.dialled.size() == 1);
    CHECK(mapped.inner.dialled.front().first == "::ffff:10.0.0.1");
}

TEST_CASE("PolicedConnector.deniedLookupIsDnsError")
{
    auto world = ConnectorWorld { { v4(127, 0, 0, 1, 0) }, policyOf({ "*:*" }, { "allowed.test" }) };
    // core::http reports AddressError as DNS-error: a denied name looks like one that did not resolve.
    auto const looked = world.dial("denied.test", 80);
    CHECK(codeOf(looked) == NetErrorCode::AddressError);
    CHECK(world.names.hosts.empty());
    CHECK(world.inner.dialled.empty());
    CHECK(verdictOf(looked) == DialVerdict::NotRefused);
}

TEST_CASE("PolicedConnector.verdictIsTheDialsOwn")
{
    // The verdict travels with each dial's failure, never through a record one WasiHost's stores share: a
    // denied dial leaves nothing behind for another dial of the same host and port to take.
    auto world = ConnectorWorld { { v4(127, 0, 0, 1, 0) }, policyOf({ "127.0.0.1:80" }) };
    CHECK(verdictOf(world.dial("localhost", 81)) == DialVerdict::DestinationDenied);
    CHECK(verdictOf(world.dial("localhost", 80)) == DialVerdict::NotRefused);
    CHECK(verdictOf(world.dial("localhost", 81)) == DialVerdict::DestinationDenied);
    CHECK(dialVerdictOf("internal-error: connection refused") == DialVerdict::NotRefused);
}

TEST_CASE("PolicedConnector.nonUnicastNeverDialled")
{
    // An unspecified, multicast or broadcast address is no destination, whatever a rule admits (as a socket's
    // connect refuses it): a literal and a name's answer alike.
    auto const all = policyOf({ "0.0.0.0/0:*", "[::]/0:*" });
    for (auto const* const literal: { "0.0.0.0", "224.0.0.1", "255.255.255.255", "::", "ff02::1" })
    {
        INFO(literal);
        auto world = ConnectorWorld { {}, all };
        auto const denied = world.dial(literal, 80);
        CHECK(codeOf(denied) == NetErrorCode::PermissionDenied);
        CHECK(world.inner.dialled.empty());
        CHECK(verdictOf(denied) == DialVerdict::DestinationDenied);
    }
    // 0.0.0.0 dials the local host on most systems: a rule that covers it by its prefix does not admit it.
    auto zero = ConnectorWorld { {}, policyOf({ "0.0.0.0/5:*" }) };
    CHECK(codeOf(zero.dial("0.0.0.0", 80)) == NetErrorCode::PermissionDenied);
    CHECK(zero.inner.dialled.empty());
    // A name that resolves to 0.0.0.0 is denied; its unicast addresses are dialled.
    auto answered = ConnectorWorld { { v4(0, 0, 0, 0, 0), v4(10, 0, 0, 1, 0) }, all };
    std::ignore = answered.dial("zero.test", 80);
    CHECK(answered.inner.dialled == std::vector<std::pair<std::string, uint16_t>> { { "10.0.0.1", 80 } });
    auto only = ConnectorWorld { { v4(0, 0, 0, 0, 0) }, all };
    CHECK(codeOf(only.dial("zero.test", 80)) == NetErrorCode::PermissionDenied);
    CHECK(only.inner.dialled.empty());
}

TEST_CASE("PolicedConnector.linkLocalKeepsZone")
{
    // A link-local answer is dialled with its zone: without it the dial has no interface to go out on.
    auto const linkLocal =
        IpSocketAddress { .address = core::net::Ipv6Address { .segments = { 0xfe80, 0, 0, 0, 0, 0, 0, 1 } },
                          .port = 0,
                          .scopeId = 3 };
    auto world = ConnectorWorld { { linkLocal }, policyOf({ "[fe80::]/10:*" }) };
    std::ignore = world.dial("printer.test", 631);
    REQUIRE(world.inner.dialled.size() == 1);
    CHECK(world.inner.dialled.front().first == "fe80::1%3");
}
