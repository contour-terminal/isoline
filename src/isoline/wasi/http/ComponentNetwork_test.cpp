// SPDX-License-Identifier: Apache-2.0
// The wasi:http network of a WASI host (P14b D3, D7), as the CLI and the C API compose it: the system's
// connector dialing literal addresses only, behind the policed connector.
#include <core/net/NetError.hpp>
#include <core/net/PlatformLoop.hpp>
#include <core/net/Sockets.hpp>
#include <core/net/testing/CoroTestSupport.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <expected>
#include <memory>
#include <optional>

#include <isoline/wasi/http/ComponentNetwork.hpp>
#include <isoline/wasi/http/testing/ClientWorld.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>

using isoline::wasi::http::ComponentNetwork;
using isoline::wasi::http::testing::policyOf;
using isoline::wasi::http::testing::Reply;
using isoline::wasi::http::testing::TestServer;

namespace
{

/// The longest a dial may take before the test fails.
constexpr auto DialDeadline = std::chrono::seconds { 10 };

/// Dials 127.0.0.1:@p port through @p network's connector, the loop turned until it ends (bounded).
[[nodiscard]] std::optional<core::net::SocketResult> dial(core::net::EventLoop& loop,
                                                          ComponentNetwork& network,
                                                          uint16_t port)
{
    auto result = std::optional<core::net::SocketResult> {};
    auto const run = [](core::net::IConnector* connector,
                        uint16_t to,
                        std::optional<core::net::SocketResult>* out) -> core::async::Task<void> {
        *out = co_await connector->connect("127.0.0.1", to, core::net::DialOptions {});
    };
    auto const finished = core::net::testing::blockOnWithin(
        loop, run(&network.services().connector, port, &result), DialDeadline);
    REQUIRE(finished);
    return result;
}

} // namespace

TEST_CASE("ComponentNetwork.policesEveryConnection")
{
    auto loop = core::net::PlatformLoop {};
    auto fixture = isoline::wasi::testing::WasiFixture {};
    fixture.useLoop(loop);
    auto server = TestServer { loop, Reply {} };

    auto denied = ComponentNetwork { loop, fixture.services().resolver, policyOf({}), nullptr };
    auto const refused = dial(loop, denied, server.port());
    REQUIRE(refused.has_value());
    REQUIRE_FALSE(refused->has_value());
    CHECK(refused->error().code == core::net::NetErrorCode::PermissionDenied);

    auto allowed =
        ComponentNetwork { loop, fixture.services().resolver, policyOf({ "127.0.0.0/8:*" }), nullptr };
    auto const connected = dial(loop, allowed, server.port());
    REQUIRE(connected.has_value());
    CHECK(connected->has_value());
}

TEST_CASE("ComponentNetwork.carriesItsTlsContext")
{
    auto loop = core::net::PlatformLoop {};
    auto fixture = isoline::wasi::testing::WasiFixture {};
    fixture.useLoop(loop);
    auto network = ComponentNetwork { loop, fixture.services().resolver, policyOf({}), nullptr };
    // None: `https` is configuration-error.
    CHECK(network.services().tls == nullptr);
}
