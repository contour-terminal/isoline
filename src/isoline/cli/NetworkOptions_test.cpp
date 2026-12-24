// SPDX-License-Identifier: Apache-2.0
// The network a component is granted (P14b D10, Task 15): `--allow-connect`, `--allow-bind`,
// `--allow-listen`,
// `--allow-lookup` and `--inherit-network` as policy rows, default deny; and `--tls-trust` (D8).
#include <core/net/IpSocketAddress.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cli/NetworkOptions.hpp>
#include <isoline/cli/Verbs.hpp>

using core::net::IpSocketAddress;
using core::net::Ipv4Address;
using isoline::cli::networkPolicyFrom;
using isoline::cli::parseVerbArguments;
using isoline::cli::RunOptions;
using isoline::cli::tlsSettingsFrom;
using isoline::cli::VerbArguments;
using isoline::cli::VerbSyntax;
using isoline::wasi::policy::NetworkOperation;
namespace http = isoline::wasi::http;

namespace
{

/// The syntax of `run`.
constexpr auto Run =
    VerbSyntax { .verb = "run", .options = RunOptions, .trailing = isoline::cli::TrailingArguments::Allowed };

/// The arguments of `run <tokens> a.wasm`, which must parse.
[[nodiscard]] VerbArguments parsed(std::vector<std::string_view> tokens)
{
    tokens.emplace_back("a.wasm");
    auto arguments = parseVerbArguments(Run, tokens);
    INFO((arguments.has_value() ? std::string {} : arguments.error()));
    REQUIRE(arguments.has_value());
    return std::move(*arguments);
}

/// The IPv4 socket address @p a.@p b.@p c.@p d:@p port.
[[nodiscard]] IpSocketAddress v4(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port)
{
    return IpSocketAddress { .address = Ipv4Address { .octets = { a, b, c, d } }, .port = port };
}

} // namespace

TEST_CASE("NetworkOptions.parse")
{
    SECTION("no flag denies everything")
    {
        auto const policy = networkPolicyFrom(parsed({}));
        REQUIRE(policy.has_value());
        CHECK_FALSE(policy->permits(NetworkOperation::Connect, v4(127, 0, 0, 1, 80)));
        CHECK_FALSE(policy->permits(NetworkOperation::Bind, v4(0, 0, 0, 0, 0)));
        CHECK_FALSE(policy->permitsLookup("localhost"));
    }
    SECTION("each flag is one row of its operation")
    {
        auto const policy = networkPolicyFrom(parsed({ "--allow-connect",
                                                       "127.0.0.1:80",
                                                       "--allow-connect=10.0.0.0/8:8000-8999",
                                                       "--allow-bind",
                                                       "*:0",
                                                       "--allow-listen",
                                                       "127.0.0.1:*",
                                                       "--allow-lookup",
                                                       "*.example.com" }));
        REQUIRE(policy.has_value());
        CHECK(policy->permits(NetworkOperation::Connect, v4(127, 0, 0, 1, 80)));
        CHECK_FALSE(policy->permits(NetworkOperation::Connect, v4(127, 0, 0, 1, 81)));
        CHECK(policy->permits(NetworkOperation::Connect, v4(10, 1, 2, 3, 8080)));
        CHECK_FALSE(policy->permits(NetworkOperation::Connect, v4(10, 1, 2, 3, 9000)));
        CHECK(policy->permits(NetworkOperation::Bind, v4(192, 168, 0, 1, 0)));
        CHECK_FALSE(policy->permits(NetworkOperation::Bind, v4(192, 168, 0, 1, 1)));
        CHECK(policy->permits(NetworkOperation::Listen, v4(127, 0, 0, 1, 4242)));
        // A rule admits its own operation only.
        CHECK_FALSE(policy->permits(NetworkOperation::Listen, v4(10, 1, 2, 3, 8080)));
        CHECK(policy->permitsLookup("www.example.com"));
        CHECK_FALSE(policy->permitsLookup("example.com"));
    }
    SECTION("--inherit-network allows everything")
    {
        auto const policy = networkPolicyFrom(parsed({ "--inherit-network" }));
        REQUIRE(policy.has_value());
        CHECK(policy->permits(NetworkOperation::Connect, v4(1, 2, 3, 4, 443)));
        CHECK(policy->permits(NetworkOperation::Listen, v4(0, 0, 0, 0, 0)));
        CHECK(policy->permitsLookup("anything.example"));
    }
    SECTION("a bad rule names its flag and value")
    {
        auto const policy = networkPolicyFrom(parsed({ "--allow-connect", "127.0.0.1/33:80" }));
        REQUIRE_FALSE(policy.has_value());
        CHECK(policy.error().starts_with("--allow-connect 127.0.0.1/33:80: "));
        auto const lookup = networkPolicyFrom(parsed({ "--allow-lookup", "a..b" }));
        REQUIRE_FALSE(lookup.has_value());
        CHECK(lookup.error().starts_with("--allow-lookup a..b: "));
    }
}

TEST_CASE("NetworkOptions.tlsTrust")
{
    auto const system = tlsSettingsFrom(parsed({}));
    REQUIRE(system.has_value());
    CHECK(system->trust == http::TrustSource::System);
    auto const file = tlsSettingsFrom(parsed({ "--tls-trust", "ca.pem" }));
    REQUIRE(file.has_value());
    CHECK(file->trust == http::TrustSource::PemFile);
    CHECK(file->pemFile == "ca.pem");
    CHECK_FALSE(tlsSettingsFrom(parsed({ "--tls-trust=" })).has_value());
}
