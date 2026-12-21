// SPDX-License-Identifier: Apache-2.0
// wasi:sockets' TCP options (P14b Task 8): the WIT's seven option pairs, one TcpOptionRows row each, over
// core-cpp's SocketOption; durations in the WIT's nanoseconds, rounded up to the kernel's seconds; 0 refused
// where the WIT says so.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>

#include <isoline/wasi/generated/BoundFunctions.hpp>
#include <isoline/wasi/sockets/HostTcpSocket.hpp>
#include <isoline/wasi/sockets/SocketOptions.hpp>
#include <isoline/wasi/testing/SocketWorld.hpp>

using namespace isoline::wasi;
using isoline::wasi::testing::caseOf;
using isoline::wasi::testing::SocketWorld;
using isoline::wasi::testing::witV4;

namespace
{

/// The methods of a resource of @p prefix in the bound functions that are options: `get-…` or `set-…` but
/// @p others.
[[nodiscard]] std::vector<std::string_view> optionFunctions(std::string_view prefix,
                                                            std::vector<std::string_view> const& others)
{
    auto names = std::vector<std::string_view> {};
    for (auto const& function: generated::boundFunctions())
    {
        if (!function.path.starts_with(prefix))
            continue;
        auto const name = function.path.substr(prefix.size());
        if ((name.starts_with("get-") || name.starts_with("set-")) && std::ranges::count(others, name) == 0)
            names.push_back(name);
    }
    return names;
}

} // namespace

TEST_CASE("TcpOptions.rowsComplete")
{
    auto const functions = optionFunctions("wasi:sockets/types#tcp-socket.",
                                           { "get-local-address",
                                             "get-remote-address",
                                             "get-is-listening",
                                             "get-address-family",
                                             "set-listen-backlog-size" });
    CHECK(functions.size() == 2 * sockets::TcpOptionRows.size());
    for (auto const name: functions)
    {
        INFO(name);
        CHECK(std::ranges::count(sockets::TcpOptionRows, name.substr(4), &sockets::WitOptionRow::stem) == 1);
    }
}

TEST_CASE("TcpOptions.roundTrips")
{
    auto world = SocketWorld {};
    auto socket = world.tcp();
    auto call = world.call();
    REQUIRE(socket->setKeepAliveEnabled(call, true)->has_value());
    CHECK(*socket->getKeepAliveEnabled(call) == true);
    // 1.5 s is rounded up to the kernel's 2 s.
    REQUIRE(socket->setKeepAliveIdleTime(call, 1'500'000'000)->has_value());
    CHECK(*socket->getKeepAliveIdleTime(call) == uint64_t { 2'000'000'000 });
    REQUIRE(socket->setKeepAliveInterval(call, 1)->has_value());
    CHECK(*socket->getKeepAliveInterval(call) == uint64_t { 1'000'000'000 });
    REQUIRE(socket->setKeepAliveCount(call, 3)->has_value());
    CHECK(*socket->getKeepAliveCount(call) == uint32_t { 3 });
    REQUIRE(socket->setHopLimit(call, 42)->has_value());
    CHECK(*socket->getHopLimit(call) == uint8_t { 42 });
    REQUIRE(socket->setReceiveBufferSize(call, 65'536)->has_value());
    CHECK(socket->getReceiveBufferSize(call)->value() >= 65'536);
    REQUIRE(socket->setSendBufferSize(call, 65'536)->has_value());
    CHECK(socket->getSendBufferSize(call)->value() >= 65'536);

    // A listening socket's options are its listener's.
    REQUIRE(socket->bind(call, witV4(127, 0, 0, 1, 0))->has_value());
    REQUIRE(socket->listen(call)->has_value());
    CHECK(*socket->getHopLimit(call) == uint8_t { 42 });
}

TEST_CASE("TcpOptions.zeroRefused")
{
    auto world = SocketWorld {};
    auto socket = world.tcp();
    auto call = world.call();
    CHECK(caseOf(*socket->setKeepAliveIdleTime(call, 0)) == "invalid-argument");
    CHECK(caseOf(*socket->setKeepAliveInterval(call, 0)) == "invalid-argument");
    CHECK(caseOf(*socket->setKeepAliveCount(call, 0)) == "invalid-argument");
    CHECK(caseOf(*socket->setHopLimit(call, 0)) == "invalid-argument");
    CHECK(caseOf(*socket->setReceiveBufferSize(call, 0)) == "invalid-argument");
    CHECK(caseOf(*socket->setSendBufferSize(call, 0)) == "invalid-argument");
    REQUIRE(socket->setKeepAliveEnabled(call, false)->has_value());
    CHECK(*socket->getKeepAliveEnabled(call) == false);
}

TEST_CASE("TcpOptions.closedIsInvalidState")
{
    auto world = SocketWorld { testing::policyOf({}) };
    auto socket = world.tcp();
    CHECK(caseOf(world.connect(*socket, witV4(127, 0, 0, 1, 80))) == "access-denied");
    auto call = world.call();
    CHECK(caseOf(*socket->getHopLimit(call)) == "invalid-state");
    CHECK(caseOf(*socket->setHopLimit(call, 1)) == "invalid-state");
}
