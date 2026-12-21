// SPDX-License-Identifier: Apache-2.0
// The network allow-list (P14b D2, Task 5): rows, default deny, checked on addresses as written (a mapped
// address as its IPv4 one), and lookup rules over ASCII names.

#include <core/net/IpSocketAddress.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/wasi/policy/ImplicitBindRows.hpp>
#include <isoline/wasi/policy/NetworkPolicy.hpp>

using namespace isoline::wasi::policy;
using core::net::IpSocketAddress;
using core::net::Ipv4Address;
using core::net::Ipv6Address;
using core::text::DomainNameError;

namespace
{

/// The IPv4 socket address @p a.@p b.@p c.@p d:@p port.
[[nodiscard]] IpSocketAddress v4(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port)
{
    return IpSocketAddress { .address = Ipv4Address { .octets = { a, b, c, d } }, .port = port };
}

/// The IPv4-mapped IPv6 socket address [::ffff:@p a.@p b.@p c.@p d]:@p port.
[[nodiscard]] IpSocketAddress mapped(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port)
{
    auto const high = static_cast<uint16_t>((a << 8U) | b);
    auto const low = static_cast<uint16_t>((c << 8U) | d);
    return IpSocketAddress { .address = Ipv6Address { .segments = { 0, 0, 0, 0, 0, 0xffff, high, low } },
                             .port = port };
}

/// The policy of the one rule @p text for @p operation; the rule must parse.
[[nodiscard]] NetworkPolicy policyOf(NetworkOperation operation, std::string_view text)
{
    auto rule = parseNetworkRule(operation, text);
    REQUIRE(rule.has_value());
    return NetworkPolicy { { *rule }, {} };
}

/// The policy of the lookup rules @p names; each must parse.
[[nodiscard]] NetworkPolicy lookupPolicyOf(std::vector<std::string_view> const& names)
{
    auto rules = std::vector<LookupRule> {};
    for (auto const name: names)
    {
        auto rule = parseLookupRule(name);
        REQUIRE(rule.has_value());
        rules.push_back(*rule);
    }
    return NetworkPolicy { {}, std::move(rules) };
}

} // namespace

TEST_CASE("Policy.defaultDeniesEverything")
{
    auto const policy = NetworkPolicy::denyAll();
    auto const loopback = v4(127, 0, 0, 1, 80);
    CHECK_FALSE(policy.permits(NetworkOperation::Connect, loopback));
    CHECK_FALSE(policy.permits(NetworkOperation::Bind, loopback));
    CHECK_FALSE(policy.permits(NetworkOperation::Listen, loopback));
    CHECK_FALSE(policy.permitsLookup("localhost"));

    auto const open = NetworkPolicy::allowAll();
    CHECK(open.permits(NetworkOperation::Connect, loopback));
    CHECK(open.permits(NetworkOperation::Bind, v4(0, 0, 0, 0, 0)));
    CHECK(open.permits(NetworkOperation::Listen, mapped(10, 0, 0, 1, 1)));
    CHECK(open.permitsLookup("localhost"));
    // The root alone names nothing to look up.
    CHECK_FALSE(open.permitsLookup("."));
}

TEST_CASE("Policy.cidrAndPortRows")
{
    auto const policy = policyOf(NetworkOperation::Connect, "10.0.0.0/8:80-443");
    CHECK(policy.permits(NetworkOperation::Connect, v4(10, 1, 2, 3, 443)));
    CHECK(policy.permits(NetworkOperation::Connect, v4(10, 1, 2, 3, 80)));
    CHECK_FALSE(policy.permits(NetworkOperation::Connect, v4(10, 1, 2, 3, 444)));
    CHECK_FALSE(policy.permits(NetworkOperation::Connect, v4(10, 1, 2, 3, 79)));
    CHECK_FALSE(policy.permits(NetworkOperation::Connect, v4(11, 0, 0, 1, 80)));
    // A row governs its operation only.
    CHECK_FALSE(policy.permits(NetworkOperation::Bind, v4(10, 1, 2, 3, 443)));

    auto const v6 = policyOf(NetworkOperation::Listen, "[2001:db8::]/32:8080");
    CHECK(v6.permits(
        NetworkOperation::Listen,
        IpSocketAddress { .address = Ipv6Address { .segments = { 0x2001, 0xdb8, 0xffff, 0, 0, 0, 0, 7 } },
                          .port = 8080 }));
    CHECK_FALSE(v6.permits(
        NetworkOperation::Listen,
        IpSocketAddress { .address = Ipv6Address { .segments = { 0x2001, 0xdb9, 0, 0, 0, 0, 0, 7 } },
                          .port = 8080 }));
    // A family never matches the other one's rows.
    CHECK_FALSE(v6.permits(NetworkOperation::Listen, v4(32, 1, 13, 184, 8080)));
}

TEST_CASE("Policy.ipv4MappedCheckedAsIpv4")
{
    // HTTP literals and the connector check a mapped address as its IPv4 address (D2); the sockets refuse one
    // before the policy is asked.
    auto const loopback = policyOf(NetworkOperation::Connect, "127.0.0.1:*");
    CHECK(loopback.permits(NetworkOperation::Connect, mapped(127, 0, 0, 1, 80)));

    auto const tenOnly = policyOf(NetworkOperation::Connect, "10.0.0.0/8:*");
    CHECK(tenOnly.permits(NetworkOperation::Connect, mapped(10, 0, 0, 1, 80)));
    CHECK_FALSE(policyOf(NetworkOperation::Connect, "192.168.0.0/16:*")
                    .permits(NetworkOperation::Connect, mapped(10, 0, 0, 1, 80)));
    // An IPv6 row spanning ::ffff:0:0/96 does not admit the mapped address: it is IPv4.
    CHECK_FALSE(policyOf(NetworkOperation::Connect, "[::]/0:*")
                    .permits(NetworkOperation::Connect, mapped(10, 0, 0, 1, 80)));
}

TEST_CASE("Policy.wildcardBindAsWritten")
{
    auto const policy = policyOf(NetworkOperation::Bind, "127.0.0.1:*");
    CHECK(policy.permits(NetworkOperation::Bind, v4(127, 0, 0, 1, 0)));
    CHECK_FALSE(policy.permits(NetworkOperation::Bind, v4(0, 0, 0, 0, 0)));
    CHECK_FALSE(policy.permits(NetworkOperation::Bind, v4(0, 0, 0, 0, 8080)));
}

TEST_CASE("Policy.lookupPatterns")
{
    auto const suffix = lookupPolicyOf({ "*.example.com" });
    CHECK(suffix.permitsLookup("a.example.com"));
    CHECK(suffix.permitsLookup("b.a.example.com"));
    CHECK(suffix.permitsLookup("A.Example.COM"));
    CHECK(suffix.permitsLookup("a.example.com."));
    CHECK_FALSE(suffix.permitsLookup("example.com"));
    CHECK_FALSE(suffix.permitsLookup("aexample.com"));
    CHECK_FALSE(suffix.permitsLookup("a.example.org"));

    auto const exact = lookupPolicyOf({ "Example.COM" });
    CHECK(exact.permitsLookup("example.com"));
    CHECK(exact.permitsLookup("example.com."));
    CHECK_FALSE(exact.permitsLookup("a.example.com"));

    auto const any = lookupPolicyOf({ "*" });
    CHECK(any.permitsLookup("localhost"));
    CHECK(any.permitsLookup("_dmarc.example"));

    CHECK_FALSE(parseLookupRule("").has_value());
    CHECK_FALSE(parseLookupRule("a..b").has_value());
    CHECK_FALSE(parseLookupRule("*.").has_value());
    CHECK_FALSE(parseLookupRule("a.*.b").has_value());
    CHECK_FALSE(parseLookupRule(std::string(64, 'a') + ".example").has_value());
}

// A Unicode rule is made ASCII by IDNA (core::text, the `wasi` profile), so it matches the Punycode a guest's
// Unicode name is converted to before the policy sees it.
TEST_CASE("Policy.lookupPatternsUnicode")
{
    auto const rule = parseLookupRule("*.bücher.example");
    REQUIRE(rule.has_value());
    CHECK(rule->name == "*.xn--bcher-kva.example");
    CHECK(NetworkPolicy { {}, { *rule } }.permitsLookup("a.xn--bcher-kva.example"));
}

TEST_CASE("Policy.asciiLookupNames")
{
    CHECK(toAsciiLookupName("Example.COM") == "example.com");
    CHECK(toAsciiLookupName("_dmarc.example") == "_dmarc.example");
    CHECK(toAsciiLookupName("r3---sn-abc.example") == "r3---sn-abc.example");
    CHECK(toAsciiLookupName("a..b") == std::unexpected { DomainNameError::EmptyLabel });
    CHECK(toAsciiLookupName("a b") == std::unexpected { DomainNameError::ForbiddenCodePoint });
    CHECK(toAsciiLookupName(std::string(64, 'a')) == std::unexpected { DomainNameError::LabelTooLong });
    CHECK(toAsciiLookupName(std::string(63, 'a')).has_value());
    // The longest name: 253 bytes without a trailing dot.
    auto const longest = std::string(63, 'a') + "." + std::string(63, 'b') + "." + std::string(63, 'c') + "."
                         + std::string(61, 'd');
    CHECK(longest.size() == 253);
    CHECK(toAsciiLookupName(longest).has_value());
    CHECK(toAsciiLookupName(longest + ".").has_value());
    CHECK(toAsciiLookupName(longest + "d") == std::unexpected { DomainNameError::TooLong });
    CHECK(toAsciiLookupName("Bücher.Example") == "xn--bcher-kva.example");
}

TEST_CASE("Policy.parseRows")
{
    auto const v6 = parseNetworkRule(NetworkOperation::Listen, "[::1]:8080");
    REQUIRE(v6.has_value());
    CHECK(v6->operation == NetworkOperation::Listen);
    REQUIRE(v6->address.network.has_value());
    CHECK(
        v6->address.network->address
        == decltype(v6->address.network->address) { Ipv6Address { .segments = { 0, 0, 0, 0, 0, 0, 0, 1 } } });
    CHECK(v6->address.prefixLength == 128);
    CHECK(v6->ports.first == 8080);
    CHECK(v6->ports.last == 8080);

    auto const any = parseNetworkRule(NetworkOperation::Connect, "*:*");
    REQUIRE(any.has_value());
    CHECK_FALSE(any->address.network.has_value());
    CHECK(any->ports.first == 0);
    CHECK(any->ports.last == 65'535);

    auto const cidr = parseNetworkRule(NetworkOperation::Bind, "10.0.0.0/8:80-443");
    REQUIRE(cidr.has_value());
    CHECK(cidr->address.prefixLength == 8);
    CHECK(cidr->ports.first == 80);
    CHECK(cidr->ports.last == 443);

    CHECK(parseNetworkRule(NetworkOperation::Connect, "[::ffff:10.0.0.1]:80").has_value());
    CHECK(parseNetworkRule(NetworkOperation::Connect, "[2001:db8::]/32:443").has_value());

    for (auto const* const refused: { "10.0.0.0/33:1",
                                      "1.2.3.4:70000",
                                      "1.2.3.4:443-80",
                                      "1.2.3.4",
                                      "1.2.3:80",
                                      "1.2.3.4.5:80",
                                      "256.0.0.1:80",
                                      "::1:80",
                                      "[::1]",
                                      "[::1:80",
                                      "[::1]x:80",
                                      "[::1]/129:80",
                                      "[1::2::3]:80",
                                      "[1:2:3:4:5:6:7:8:9]:80",
                                      "*/8:80",
                                      "example.com:80",
                                      "1.2.3.4:",
                                      "1.2.3.4:-80",
                                      "" })
    {
        INFO(refused);
        CHECK_FALSE(parseNetworkRule(NetworkOperation::Connect, refused).has_value());
    }
}

TEST_CASE("Policy.parseIpAddresses")
{
    CHECK(parseIpAddress("127.0.0.1") == IpAddress { Ipv4Address { .octets = { 127, 0, 0, 1 } } });
    CHECK(parseIpAddress("::") == IpAddress { Ipv6Address {} });
    CHECK(parseIpAddress("fe80::1")
          == IpAddress { Ipv6Address { .segments = { 0xfe80, 0, 0, 0, 0, 0, 0, 1 } } });
    CHECK(parseIpAddress("1:2:3:4:5:6:7:8")
          == IpAddress { Ipv6Address { .segments = { 1, 2, 3, 4, 5, 6, 7, 8 } } });
    CHECK(parseIpAddress("::ffff:192.0.2.1")
          == IpAddress { Ipv6Address { .segments = { 0, 0, 0, 0, 0, 0xffff, 0xc000, 0x0201 } } });
    for (auto const* const refused: { "",
                                      "1.2.3",
                                      "01.2.3.4x",
                                      "1..2.3",
                                      ":::",
                                      "1::2::3",
                                      "12345::",
                                      "g::",
                                      "1:2:3:4:5:6:7:8:9",
                                      "::1%eth0",
                                      "010.0.0.1",
                                      "1.2.3.04",
                                      "::ffff:1.2.3.04" })
    {
        INFO(refused);
        CHECK_FALSE(parseIpAddress(refused).has_value());
    }
}

TEST_CASE("Policy.implicitBindRowsComplete")
{
    // Every WIT operation that may bind a socket the guest left unbound (D2).
    auto const mayBindImplicitly = std::to_array<std::string_view>(
        { "tcp-socket.listen", "tcp-socket.connect", "udp-socket.connect", "udp-socket.send" });
    for (auto const operation: mayBindImplicitly)
    {
        INFO(operation);
        CHECK(std::ranges::count(ImplicitBindRows, operation, &ImplicitBindRow::operation) == 1);
    }
    CHECK(ImplicitBindRows.size() == mayBindImplicitly.size());
    CHECK(implicitBindCheckOf("tcp-socket.listen") == ImplicitBindCheck::BindWildcardThenListen);
    CHECK(implicitBindCheckOf("tcp-socket.connect") == ImplicitBindCheck::NotChecked);
    CHECK(implicitBindCheckOf("udp-socket.send") == ImplicitBindCheck::NotChecked);
}
