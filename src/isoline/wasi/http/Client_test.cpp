// SPDX-License-Identifier: Apache-2.0
// wasi:http/client#send (P14b Task 13, D2, D7): a request sent to a loopback server the test owns, the
// network policy checked on every resolved address before a dial, request-options' deadlines, and errors
// mapped one to one onto the WIT's error-code.

#include <core/async/SyncRun.hpp>
#include <core/async/testing/ManualExecutor.hpp>
#include <core/net/NetError.hpp>
#include <core/net/Sockets.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/testing/Environment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/wasi/HostBytes.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/http/HostClient.hpp>
#include <isoline/wasi/http/testing/ClientWorld.hpp>

using namespace isoline::wasi::http;
using isoline::wasi::http::testing::Answer;
using isoline::wasi::http::testing::bytesOf;
using isoline::wasi::http::testing::ClientWorld;
using isoline::wasi::http::testing::policyOf;
using isoline::wasi::http::testing::Reply;
using isoline::wasi::http::testing::ServerMode;
using isoline::wasi::http::testing::TestServer;
using isoline::wasi::http::testing::textOf;

namespace
{

/// `127.0.0.1:<port>`.
[[nodiscard]] std::string loopbackAuthority(uint16_t port)
{
    return "127.0.0.1:" + std::to_string(port);
}

/// The values of @p name in @p fields.
[[nodiscard]] std::vector<std::string> valuesOf(core::http::Fields const& fields, std::string_view name)
{
    auto values = std::vector<std::string> {};
    for (auto const value: fields.get(name))
        values.emplace_back(value);
    return values;
}

/// A port nothing listens on: a listener's, closed again.
[[nodiscard]] uint16_t closedPort(core::net::EventLoop& loop)
{
    auto listener = core::net::listen(loop, "127.0.0.1", 0);
    REQUIRE(listener.has_value());
    auto const local = (*listener)->localEndpoint();
    REQUIRE(local.has_value());
    auto const address = core::net::toIpSocketAddress(*local);
    REQUIRE(address.has_value());
    (*listener)->close();
    return address->port;
}

/// Nanoseconds of @p duration, as request-options carry them.
[[nodiscard]] Duration nanosecondsOf(std::chrono::nanoseconds duration)
{
    return static_cast<Duration>(duration.count());
}

} // namespace

TEST_CASE("Client.getRoundTrip")
{
    auto world = ClientWorld {};
    auto server = TestServer { world.loop,
                               Reply { .status = 200, .body = "hello", .fields = { { "x-answer", "1" } } } };
    auto response = world.send(world.get(loopbackAuthority(server.port()), "/a?b"));
    REQUIRE(response.has_value());
    auto const answer = world.read(*response);
    CHECK(answer.status == 200);
    CHECK(answer.body == "hello");
    REQUIRE(server.seen.size() == 1);
    CHECK(server.seen.front().method == "GET");
    CHECK(server.seen.front().target == "/a?b");
    CHECK(valuesOf(server.seen.front().fields, "host")
          == std::vector<std::string> { loopbackAuthority(server.port()) });
    auto const kept =
        std::ranges::find(answer.headers.entries, std::string_view { "x-answer" }, &FieldEntry::name);
    REQUIRE(kept != answer.headers.entries.end());
    CHECK(textOf(kept->value) == "1");
    // The name resolves through the policed resolver, and the dial is of its literal.
    auto named = world.send(world.get("localhost:" + std::to_string(server.port())));
    REQUIRE(named.has_value());
    CHECK(world.read(*named).status == 200);
    CHECK(world.dialler.dialled.back() == "127.0.0.1");
}

TEST_CASE("Client.pathNoneIsSlash")
{
    auto world = ClientWorld {};
    auto server = TestServer { world.loop, Reply {} };
    auto response = world.send(world.get(loopbackAuthority(server.port()), std::nullopt));
    REQUIRE(response.has_value());
    std::ignore = world.read(*response);
    REQUIRE(server.seen.size() == 1);
    CHECK(server.seen.front().target == "/");
}

TEST_CASE("Client.forbiddenHeadersNotSent")
{
    auto world = ClientWorld {};
    auto server = TestServer { world.loop, Reply {} };
    auto headers = std::make_shared<FieldsData>();
    headers->entries.push_back(FieldEntry { .name = "te", .value = bytesOf("trailers") });
    headers->entries.push_back(FieldEntry { .name = "content-length", .value = bytesOf("0") });
    headers->entries.push_back(FieldEntry { .name = "x-kept", .value = bytesOf("yes") });
    auto request = world.request(RequestLine { .pathWithQuery = "/",
                                               .scheme = Scheme { std::in_place_index<0> },
                                               .authority = loopbackAuthority(server.port()) },
                                 headers);
    auto response = world.send(std::move(request));
    REQUIRE(response.has_value());
    std::ignore = world.read(*response);
    REQUIRE(server.seen.size() == 1);
    auto const& fields = server.seen.front().fields;
    CHECK(valuesOf(fields, "x-kept") == std::vector<std::string> { "yes" });
    CHECK(valuesOf(fields, "te").empty());
    CHECK(valuesOf(fields, "transfer-encoding").empty());
    CHECK(valuesOf(fields, "content-length").size() <= 1);
}

TEST_CASE("Client.timeoutsFromOptions")
{
    using namespace std::chrono_literals;
    CHECK(deadlineOf(std::nullopt, 7ms) == 7ms);
    CHECK(deadlineOf(Duration { 0 }, 7ms) == 1ms);
    CHECK(deadlineOf(Duration { 1 }, 7ms) == 1ms);
    CHECK(deadlineOf(nanosecondsOf(5s), 7ms) == 5000ms);
    CHECK(deadlineOf(nanosecondsOf(1500us), 7ms) == 2ms);

    auto world = ClientWorld {};
    auto server = TestServer { world.loop, Reply {}, ServerMode::Silent };
    for (auto const timeout: { nanosecondsOf(100ms), Duration { 0 } })
    {
        auto options = std::make_shared<OptionsData>();
        options->firstByte = timeout;
        auto const started = std::chrono::steady_clock::now();
        auto response =
            world.send(world.request(RequestLine { .pathWithQuery = "/",
                                                   .scheme = Scheme { std::in_place_index<0> },
                                                   .authority = loopbackAuthority(server.port()) },
                                     std::make_shared<FieldsData>(),
                                     options));
        CHECK(ClientWorld::caseOf(response) == "HTTP-response-timeout");
        CHECK(std::chrono::steady_clock::now() - started < 5s);
    }
}

TEST_CASE("Client.authorityLiteralAndTrailingDot")
{
    auto world = ClientWorld {};
    CHECK(ClientWorld::caseOf(world.send(world.get("10.0.0.1:80"))) == "destination-IP-prohibited");
    CHECK(ClientWorld::caseOf(world.send(world.get("far.test.:80"))) == "destination-IP-prohibited");
    CHECK(ClientWorld::caseOf(world.send(world.get("[::ffff:10.0.0.1]:80"))) == "destination-IP-prohibited");
    CHECK(world.dialler.dialled.empty());
}

TEST_CASE("Client.refusedIsConnectionRefused")
{
    auto world = ClientWorld {};
    auto const port = closedPort(world.loop);
    CHECK(ClientWorld::caseOf(world.send(world.get(loopbackAuthority(port)))) == "connection-refused");
}

TEST_CASE("Client.policyDeniedDestination")
{
    auto world = ClientWorld {};
    CHECK(ClientWorld::caseOf(world.send(world.get("far.test:80"))) == "destination-IP-prohibited");
    CHECK(world.names.lookups == std::vector<std::string> { "far.test" });
    CHECK(world.dialler.dialled.empty());
}

TEST_CASE("Client.refusalIsItsCodeNotItsWords")
{
    // #449: a dial refused by a rule is destination-IP-prohibited by its code, PermissionDenied, whatever
    // words its context has (the policy's, the OS's, none) -- and the policy's words on another code are not
    // one.
    for (auto const* const words: { "the network policy denies every address of 127.0.0.1", "EACCES", "" })
    {
        INFO(words);
        auto world = ClientWorld {};
        world.dialler.failures.insert_or_assign(
            "127.0.0.1", core::net::makeNetError(core::net::NetErrorCode::PermissionDenied, 0, words));
        CHECK(ClientWorld::caseOf(world.send(world.get("127.0.0.1:80"))) == "destination-IP-prohibited");
    }
    auto world = ClientWorld {};
    world.dialler.failures.insert_or_assign(
        "127.0.0.1",
        core::net::makeNetError(
            core::net::NetErrorCode::SystemError, 0, "the network policy denies every address of 127.0.0.1"));
    CHECK(ClientWorld::caseOf(world.send(world.get("127.0.0.1:80"))) == "internal-error");
}

TEST_CASE("Client.deniedLookupIsDnsError")
{
    auto world = ClientWorld { policyOf({ "127.0.0.0/8:*" }, { "a.test" }) };
    auto const response = world.send(world.get("localhost:80"));
    REQUIRE(ClientWorld::caseOf(response) == "DNS-error");
    auto const& payload = std::get<caseIndexOf<ErrorCode>("DNS-error")>(response.error()).value;
    CHECK_FALSE(payload.rcode.has_value());
    CHECK_FALSE(payload.infoCode.has_value());
    CHECK(world.names.lookups.empty());
    CHECK(world.dialler.dialled.empty());
}

TEST_CASE("Client.otherSchemeIsProtocolError")
{
    auto world = ClientWorld {};
    auto request = world.request(RequestLine { .pathWithQuery = "/",
                                               .scheme = Scheme { std::in_place_index<2>, "ftp" },
                                               .authority = "127.0.0.1:21" });
    auto const sent = world.send(std::move(request));
    CHECK(ClientWorld::caseOf(sent) == "HTTP-protocol-error");
    CHECK(world.dialler.dialled.empty());
}

TEST_CASE("Client.keepAliveAcrossRequests")
{
    auto world = ClientWorld {};
    auto server = TestServer { world.loop, Reply { .body = "again" } };
    for ([[maybe_unused]] auto const round: std::views::iota(0, 2))
    {
        auto response = world.send(world.get(loopbackAuthority(server.port())));
        REQUIRE(response.has_value());
        CHECK(world.read(*response).body == "again");
    }
    CHECK(world.dialler.dialled.size() == 1);
    CHECK(server.accepts == 1);
    CHECK(server.seen.size() == 2);
}

TEST_CASE("Client.keptResponsesAreCountedAgainstTheStoresHttpBytes")
{
    // A response's head outlives its connection, which goes back to the pool once the body ended: only
    // WasiLimits::maxHttpHostBytes bounds how many of them a guest keeps, and how often it clones one's
    // fields.
    constexpr auto Lines = std::size_t { 8 };
    constexpr auto LineBytes = std::size_t { 4096 };
    constexpr auto MostKept = isoline::wasi::WasiLimits {}.maxHttpHostBytes / (Lines * LineBytes);
    auto world = ClientWorld {};
    auto reply = Reply {};
    for (auto const line: std::views::iota(std::size_t { 0 }, Lines))
        reply.fields.emplace_back("x-" + std::to_string(line), std::string(LineBytes, 'v'));
    auto server = TestServer { world.loop, reply };

    using Response = typed::Own<isoline::wasi::generated::http::types::IResponse>;
    auto kept = std::vector<Response> {};
    auto refusal = std::optional<ErrorCode> {};
    for ([[maybe_unused]] auto const round: std::views::iota(std::size_t { 0 }, MostKept + 1))
    {
        auto response = world.send(world.get(loopbackAuthority(server.port())));
        if (!response)
        {
            refusal = response.error();
            break;
        }
        kept.push_back(std::move(*response));
    }
    REQUIRE(refusal.has_value());
    CHECK(ClientWorld::labelOf(*refusal) == "internal-error");
    // Close to the cap, so that it is the heads' bytes that are counted.
    CHECK(kept.size() > MostKept * 9 / 10);

    // A clone of what a peer sent is refused as well.
    auto call = world.call();
    auto const& types = world.host().resourceTypes();
    auto* const response =
        call.object<isoline::wasi::generated::http::types::IResponse>(types.httpTypesResponse, kept.front());
    REQUIRE(response != nullptr);
    auto const headers = response->getHeaders(call);
    REQUIRE(headers.has_value());
    auto* const fields =
        call.object<isoline::wasi::generated::http::types::IFields>(types.httpTypesFields, *headers);
    REQUIRE(fields != nullptr);
    CHECK_FALSE(fields->clone(call).has_value());

    // One that is gone makes room for the next.
    CHECK(world.read(kept.back()).status == 200);
    CHECK(world.send(world.get(loopbackAuthority(server.port()))).has_value());
}

TEST_CASE("Client.aResponseWithoutRoomInTheStoresHttpBytesIsAnError")
{
    auto world = ClientWorld {};
    auto server = TestServer { world.loop, Reply {} };
    auto call = world.call();
    auto const& budget = call.state<isoline::wasi::WasiContext>().httpBytes();
    REQUIRE(budget->held() == 0);
    auto first = world.send(world.get(loopbackAuthority(server.port())));
    REQUIRE(first.has_value());
    auto const needed = budget->held();
    CHECK(world.read(*first).status == 200);
    REQUIRE(budget->held() == 0);

    // Its fields alone would fit where the object the guest holds does not; with one byte too few for both,
    // the fields do not fit beside it. Nothing of a refused response stays counted.
    auto others = isoline::wasi::HostBytesCharge { budget };
    for (auto const room: { sizeof(HostResponse) - 1, needed - 1 })
    {
        CAPTURE(room, needed);
        REQUIRE(others.resize(budget->cap() - room) == isoline::wasi::BudgetAnswer::Taken);
        auto const refused = world.send(world.get(loopbackAuthority(server.port())));
        CHECK(ClientWorld::caseOf(refused) == "internal-error");
        CHECK(budget->held() == budget->cap() - room);
    }
    CHECK(server.seen.size() == 3);
    REQUIRE(others.resize(budget->cap() - needed) == isoline::wasi::BudgetAnswer::Taken);
    CHECK(world.send(world.get(loopbackAuthority(server.port()))).has_value());
}

TEST_CASE("Tls.withoutTlsBuildIsConfigurationError")
{
    // A client without a TLS context: what a build without ISOLINE_WITH_TLS has.
    auto world = ClientWorld {};
    auto server = TestServer { world.loop, Reply {} };
    auto request = world.request(RequestLine { .pathWithQuery = "/",
                                               .scheme = Scheme { std::in_place_index<1> },
                                               .authority = loopbackAuthority(server.port()) });
    auto const sent = world.send(std::move(request));
    CHECK(ClientWorld::caseOf(sent) == "configuration-error");
    CHECK(server.seen.empty());
    if (hasTls())
        return;
    // Built without TLS, there is no context to build at all: none, and never an unverified one.
    auto files = core::platform::testing::InMemoryFileSystem {};
    auto environment = core::testing::FakeEnvironment {};
    auto executor = core::async::testing::ManualExecutor {};
    auto const context = core::async::syncRun(makeClientTls(
        TlsSettings {},
        TlsServices { .files = files, .environment = environment, .home = executor, .blocking = executor }));
    REQUIRE(context.has_value());
    CHECK(*context == nullptr);
}

TEST_CASE("Client.authorityRows")
{
    // A request line the guest's setters never made (they hold the authority to RFC 3986): what the client
    // cannot dial is an invalid URI, and nothing is dialled. The userinfo is not the host.
    auto world = ClientWorld {};
    CHECK(world.client().idleConnections() == 0);
    for (auto const& authority: std::vector<std::optional<std::string>> {
             std::nullopt, "", "[::1", "[::1]x", ":80", "user@:80", "host:8x" })
    {
        INFO(authority.value_or("(none)"));
        auto request = world.request(RequestLine { .pathWithQuery = "/", .authority = authority });
        auto const sent = world.send(std::move(request));
        CHECK(ClientWorld::caseOf(sent) == "HTTP-request-URI-invalid");
    }
    // A method token and a target core::http refuses to send.
    constexpr auto Other = std::variant_size_v<Method> - 1;
    auto badMethod = world.request(
        RequestLine { .method = Method { std::in_place_index<Other>,
                                         std::variant_alternative_t<Other, Method> { .value = "NO GOOD" } },
                      .pathWithQuery = "/",
                      .authority = "127.0.0.1:1" });
    auto const methodSent = world.send(std::move(badMethod));
    CHECK_FALSE(methodSent.has_value());
    auto badTarget = world.request(RequestLine { .pathWithQuery = "no slash", .authority = "127.0.0.1:1" });
    auto const targetSent = world.send(std::move(badTarget));
    CHECK_FALSE(targetSent.has_value());
    CHECK(world.dialler.dialled.empty());
}
