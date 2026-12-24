// SPDX-License-Identifier: Apache-2.0
// The connector seam (P14b D2, D3, Task 13): a name resolves through the policed resolver, every address is
// checked as a Connect before anything is dialled, the dial is of the checked literal (never of the name
// again), and a destination denied outright fails with its code, PermissionDenied, for the HTTP client to
// name (#449: never with words it has to match).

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

#include <chrono>
#include <cstdint>
#include <map>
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
    explicit FixedResolver(std::vector<IpSocketAddress> const& addresses)
    {
        for (auto const& address: addresses)
            answer.push_back(core::net::toEndpoint(address));
    }

    [[nodiscard]] core::async::Task<core::net::ResolveResult> resolve(std::string host,
                                                                      std::uint16_t /*port*/,
                                                                      core::net::EventLoop* /*loop*/) override
    {
        hosts.push_back(std::move(host));
        co_return answer;
    }

    std::vector<std::string> hosts;       ///< The names asked for.
    std::vector<ResolvedEndpoint> answer; ///< What every name resolves to.
};

/// A connector that keeps what it was asked to dial and fails every dial, by default as refused
/// (ConnRefused): what the policed connector dials, without dialling.
class RecordingConnector final: public core::net::IConnector
{
  public:
    [[nodiscard]] core::async::Task<core::net::SocketResult> connect(
        std::string host, std::uint16_t port, core::net::DialOptions /*options*/) override
    {
        auto const failure = failures.find(host);
        auto const code = failure != failures.end() ? failure->second : NetErrorCode::ConnRefused;
        if (auto const delay = delays.find(host); delay != delays.end() && clock != nullptr)
            clock->advance(delay->second);
        dialled.emplace_back(std::move(host), port);
        co_return std::unexpected { core::net::makeNetError(code) };
    }

    std::vector<std::pair<std::string, uint16_t>> dialled; ///< The hosts and ports dialled.
    std::map<std::string, NetErrorCode> failures; ///< How a dial of a host fails, if not ConnRefused.
    std::map<std::string, std::chrono::milliseconds> delays; ///< How long a dial of a host takes, if any.
    core::platform::ManualClock* clock = nullptr;            ///< The clock a dial's delay advances.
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

    /// Dials @p host : @p port within @p budget, all candidates together.
    [[nodiscard]] core::net::SocketResult dialWithin(std::string host,
                                                     uint16_t port,
                                                     std::chrono::milliseconds budget) const
    {
        auto options = core::net::DialOptions {};
        options.connectTimeout = budget;
        return core::async::syncRun(connector->connect(std::move(host), port, options));
    }

    core::platform::ManualClock clock;
    core::net::testing::TestLoop loop { clock };
    FixedResolver names;
    LookupGate gate { 4 };
    RecordingConnector inner;
    std::unique_ptr<core::net::IAsyncAddressResolver> resolver;
    std::unique_ptr<core::net::IConnector> connector;
};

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
}

TEST_CASE("PolicedConnector.deniedDestinationDialsNothing")
{
    auto world = ConnectorWorld { { v4(10, 0, 0, 1, 0) }, policyOf({ "127.0.0.0/8:*" }) };
    auto const denied = world.dial("a.test", 80);
    CHECK(codeOf(denied) == NetErrorCode::PermissionDenied);
    CHECK(world.inner.dialled.empty());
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
    CHECK(codeOf(world.dial("10.0.0.1", 80)) == NetErrorCode::PermissionDenied);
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
}

TEST_CASE("PolicedConnector.refusalIsTheDialsOwn")
{
    // The refusal travels with each dial's failure, as its code, never through a record one WasiHost's stores
    // share: a denied dial leaves nothing behind for another dial of the same host and port to take.
    auto world = ConnectorWorld { { v4(127, 0, 0, 1, 0) }, policyOf({ "127.0.0.1:80" }) };
    CHECK(codeOf(world.dial("localhost", 81)) == NetErrorCode::PermissionDenied);
    CHECK(codeOf(world.dial("localhost", 80)) == NetErrorCode::ConnRefused);
    CHECK(codeOf(world.dial("localhost", 81)) == NetErrorCode::PermissionDenied);
}

TEST_CASE("PolicedConnector.candidatesRankByReach")
{
    // Several candidates rank as core::net's own dial ranks them (core-cpp#153): a failure that reached the
    // network or the peer over a denial over one of this machine's own, and the last within a rank. So one
    // address that reached the network means the destination is not prohibited as a whole, and an address
    // this machine cannot dial never hides another's denial, whatever order the resolver answered in.
    auto const loopback = policyOf({ "127.0.0.0/8:*" });
    auto const denied = v4(10, 0, 0, 1, 0);
    auto const refused = v4(127, 0, 0, 2, 0);
    auto const local = v4(127, 0, 0, 3, 0);
    auto const osDenied = v4(127, 0, 0, 4, 0);
    auto const unreachable = v4(127, 0, 0, 5, 0);
    struct Case
    {
        std::vector<IpSocketAddress> answer;
        NetErrorCode expected;
    };
    for (auto const& [answer, expected]: {
             Case { .answer = { denied, denied }, .expected = NetErrorCode::PermissionDenied },
             Case { .answer = { denied, refused }, .expected = NetErrorCode::ConnRefused },
             Case { .answer = { refused, denied }, .expected = NetErrorCode::ConnRefused },
             Case { .answer = { denied, local }, .expected = NetErrorCode::PermissionDenied },
             Case { .answer = { local, denied }, .expected = NetErrorCode::PermissionDenied },
             Case { .answer = { local, refused }, .expected = NetErrorCode::ConnRefused },
             Case { .answer = { refused, local }, .expected = NetErrorCode::ConnRefused },
             Case { .answer = { refused, osDenied }, .expected = NetErrorCode::ConnRefused },
             Case { .answer = { osDenied, local }, .expected = NetErrorCode::PermissionDenied },
             Case { .answer = { refused, unreachable }, .expected = NetErrorCode::HostUnreach },
             Case { .answer = { unreachable, refused }, .expected = NetErrorCode::ConnRefused },
         })
    {
        auto world = ConnectorWorld { answer, loopback };
        world.inner.failures.insert_or_assign("127.0.0.3", NetErrorCode::Unsupported);
        world.inner.failures.insert_or_assign("127.0.0.4", NetErrorCode::PermissionDenied);
        world.inner.failures.insert_or_assign("127.0.0.5", NetErrorCode::HostUnreach);
        auto const dialled = world.dial("several.test", 80);
        CHECK(codeOf(dialled) == expected);
        for (auto const& [host, port]: world.inner.dialled)
            CHECK(host != "10.0.0.1"); // A denied candidate is never dialled.
    }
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

TEST_CASE("PolicedConnector.deadlineSpentIsTimeout")
{
    // The budget runs out after an admitted candidate failed on this machine: the dial reports the timeout
    // (as core::net's own dial does), not the denial before it, and the candidate after it is never dialled.
    auto world = ConnectorWorld { { v4(10, 0, 0, 1, 0), v4(127, 0, 0, 3, 0), v4(127, 0, 0, 2, 0) },
                                  policyOf({ "127.0.0.0/8:*" }) };
    world.inner.clock = &world.clock;
    world.inner.failures.insert_or_assign("127.0.0.3", NetErrorCode::Unsupported);
    world.inner.delays.insert_or_assign("127.0.0.3", std::chrono::milliseconds { 1000 });
    auto const dialled = world.dialWithin("late.test", 80, std::chrono::milliseconds { 500 });
    CHECK(codeOf(dialled) == NetErrorCode::Timeout);
    CHECK(world.inner.dialled == std::vector<std::pair<std::string, uint16_t>> { { "127.0.0.3", 80 } });
}

TEST_CASE("PolicedConnector.noCandidateIsAddressError")
{
    // A lookup that answered no IP address leaves nothing for the policy to deny: the name did not resolve
    // (AddressError, which core::http reports as DNS-error), whatever resolver the connector was given.
    auto const policy = policyOf({ "*:*" });
    for (auto const& answer:
         { std::vector<ResolvedEndpoint> {}, std::vector<ResolvedEndpoint> { ResolvedEndpoint {} } })
    {
        auto clock = core::platform::ManualClock {};
        auto loop = core::net::testing::TestLoop { clock };
        auto names = FixedResolver { {} };
        names.answer = answer;
        auto inner = RecordingConnector {};
        auto const connector = makePolicedConnector(inner, names, loop, policy);
        auto const dialled =
            core::async::syncRun(connector->connect("empty.test", 80, core::net::DialOptions {}));
        CHECK(codeOf(dialled) == NetErrorCode::AddressError);
        CHECK(inner.dialled.empty());
    }
}
