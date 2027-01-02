// SPDX-License-Identifier: Apache-2.0
// The wasi:http service and middleware worlds (P14b Task 14, D9): each request served by a fresh store and
// the guest's `wasi:http/handler#handle` export, its response streamed back; a trap before the head is a
// 500 for that store only, one after it aborts the connection; a guest error-code is a status by
// ResponseStatusRows; a middleware's imported handler forwards through the client under the WasiHost's
// policy. The pinned suite's http-service guests run where the suite was fetched (wasi-testsuite-fetch).

#include <core/http/Message.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <variant>

#include <isoline/wasi/Pump.hpp>
#include <isoline/wasi/http/HostService.hpp>
#include <isoline/wasi/http/testing/ClientWorld.hpp>
#include <isoline/wasi/http/testing/HttpServiceGuest.hpp>
#include <isoline/wasi/http/testing/ServiceWorld.hpp>
#include <isoline/wasi/http/testing/StalledServer.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

using namespace isoline::wasi::http;
using isoline::wasi::http::testing::Asked;
using isoline::wasi::http::testing::HttpMiddlewareGuest;
using isoline::wasi::http::testing::HttpServiceGuest;
using isoline::wasi::http::testing::policyOf;
using isoline::wasi::http::testing::Reply;
using isoline::wasi::http::testing::ServiceWorld;
using isoline::wasi::http::testing::StalledServer;
using isoline::wasi::http::testing::StoreFactory;
using isoline::wasi::http::testing::suiteGuest;
using isoline::wasi::http::testing::TestServer;
using isoline::wasi::testing::componentBytes;

namespace
{

/// The one value of the field @p name in @p fields; empty when it has none.
[[nodiscard]] std::string fieldOf(core::http::Fields const& fields, std::string_view name)
{
    auto const values = fields.get(name);
    return values.size() == 1 ? std::string { values.front() } : std::string {};
}

/// Whether @p lines (a CallLog's) name `wasi:http/handler#handle` reached as @p direction.
[[nodiscard]] bool reachedHandle(std::string const& lines, std::string_view direction)
{
    return lines.contains("wasi:http/handler#handle " + std::string { direction } + "\n");
}

/// Why a case of the pinned suite's guests skips.
constexpr auto NotFetched = "the pinned wasi-testsuite is not fetched (target wasi-testsuite-fetch)";

} // namespace

TEST_CASE("Service.requestLineOfIncomingHead")
{
    auto head = core::http::RequestHead {};
    head.method = *core::http::Method::parse("PURGE");
    head.target = *core::http::RequestTarget::parse("/a/b?c=d");
    REQUIRE(head.fields.append("Host", "127.0.0.1:8080").has_value());
    auto const line = requestLineOf(head);
    REQUIRE(line.method.index() == std::variant_size_v<Method> - 1);
    CHECK(std::get<std::variant_size_v<Method> - 1>(line.method).value == "PURGE");
    CHECK(line.pathWithQuery == "/a/b?c=d");
    REQUIRE(line.scheme.has_value());
    CHECK(line.scheme->index() == 0); // HTTP
    CHECK(line.authority == "127.0.0.1:8080");

    head.method = *core::http::Method::parse("POST");
    CHECK(requestLineOf(head).method.index() == 2);
    head.fields = {};
    CHECK_FALSE(requestLineOf(head).authority.has_value());
}

TEST_CASE("Service.errorStatusRows")
{
    auto world = ServiceWorld { componentBytes(HttpServiceGuest) };
    CHECK(world.ask(Asked { .target = "/timeout" }).status == 504);
    CHECK(world.ask(Asked { .target = "/internal" }).status == 500);
    CHECK(world.ask(Asked { .target = "/refused" }).status == 502);
    CHECK(responseStatusOf(ErrorCode { std::in_place_index<caseIndexOf<ErrorCode>("HTTP-response-timeout")> })
          == 504);
    CHECK(responseStatusOf(
              ErrorCode { std::in_place_index<caseIndexOf<ErrorCode>("destination-IP-prohibited")> })
          == 502);
    CHECK(responseStatusOf(ErrorCode { std::in_place_index<caseIndexOf<ErrorCode>("loop-detected")> })
          == 500);
}

TEST_CASE("Service.respondsWithGuestBody")
{
    auto world = ServiceWorld { componentBytes(HttpServiceGuest) };
    auto const served = world.ask(Asked { .target = "/ok" });
    CHECK(served.status == 200);
    CHECK(served.body == "ok\n");
    CHECK_FALSE(served.bodyError.has_value());
}

TEST_CASE("Service.handlerOfACompatibleVersion")
{
    // A toolchain's guest exports the 0.3 release it was built against, not this host's.
    auto text = std::string { HttpServiceGuest };
    auto const hosts = std::string_view { "(export \"wasi:http/handler@0.3.2\"" };
    auto const at = text.find(hosts);
    REQUIRE(at != std::string::npos);
    text.replace(at, hosts.size(), "(export \"wasi:http/handler@0.3.0\"");
    auto world = ServiceWorld { componentBytes(text) };
    auto const served = world.ask(Asked { .target = "/ok" });
    CHECK(served.status == 200);
    CHECK(served.body == "ok\n");
}

TEST_CASE("Service.trapIsolated")
{
    auto world = ServiceWorld { componentBytes(HttpServiceGuest) };
    CHECK(world.ask(Asked { .target = "/boom" }).status == 500);
    // The next request gets a store of its own, untouched by the trap.
    auto const next = world.ask(Asked { .target = "/ok" });
    CHECK(next.status == 200);
    CHECK(next.body == "ok\n");
    CHECK(world.storesMade() == 2);
}

TEST_CASE("Service.trapAfterHeadAborts")
{
    auto world = ServiceWorld { componentBytes(HttpServiceGuest) };
    auto const served = world.ask(Asked { .target = "/abort" });
    // The head went out before the trap: the status stays the guest's, and the body ends without its last
    // chunk, the connection closed.
    CHECK(served.status == 200);
    CHECK(served.bodyError.has_value());
    CHECK_FALSE(served.body.contains("ok"));
}

TEST_CASE("Service.exportReachedIsRecorded")
{
    auto world = ServiceWorld { componentBytes(HttpServiceGuest) };
    CHECK_FALSE(reachedHandle(world.log.lines(), "export"));
    CHECK(world.ask(Asked { .target = "/ok" }).status == 200);
    CHECK(reachedHandle(world.log.lines(), "export"));
    CHECK_FALSE(reachedHandle(world.log.lines(), "import"));
}

TEST_CASE("Middleware.forwardsThroughClient")
{
    auto world = ServiceWorld { componentBytes(HttpMiddlewareGuest) };
    auto upstream = TestServer { world.loop, Reply { .status = 201, .body = "upstream" } };
    auto const served = world.handle(Asked { .method = "POST", .target = "/x?y", .body = "sent" },
                                     "127.0.0.1:" + std::to_string(upstream.port()));
    CHECK(served.status == 201);
    CHECK(served.body == "upstream");
    REQUIRE(upstream.seen.size() == 1);
    CHECK(upstream.seen.front().method == "POST");
    CHECK(upstream.seen.front().target == "/x?y");
    CHECK(upstream.seen.front().body == "sent");
    CHECK(reachedHandle(world.log.lines(), "export"));
    CHECK(reachedHandle(world.log.lines(), "import"));
}

TEST_CASE("Middleware.hopByHopFieldsNotForwarded")
{
    // An incoming request's fields reach a head again only when a middleware forwards it: its `host` and
    // hop-by-hop fields (ForbiddenFieldRows) are the connection's, as its framing fields are.
    auto incoming = core::http::Fields {};
    REQUIRE(incoming.append("Host", "127.0.0.1:1").has_value());
    REQUIRE(incoming.append("Connection", "keep-alive").has_value());
    REQUIRE(incoming.append("Content-Length", "3").has_value());
    REQUIRE(incoming.append("X-Kept", "1").has_value());
    auto const head = headFieldsOf(fieldsDataOf(incoming));
    REQUIRE(head.entries().size() == 1);
    CHECK(fieldOf(head, "x-kept") == "1");
}

TEST_CASE("Middleware.deniedIsBadGateway")
{
    auto world = ServiceWorld { componentBytes(HttpMiddlewareGuest), policyOf({ "127.0.0.1:1" }) };
    auto upstream = TestServer { world.loop, Reply {} };
    auto const served = world.handle(Asked {}, "127.0.0.1:" + std::to_string(upstream.port()));
    CHECK(served.status == 502);
    CHECK(upstream.accepts == 0);
}

TEST_CASE("Service.staticAndNotFound")
{
    auto const guest = suiteGuest("http-service");
    if (!guest)
        SKIP(NotFetched);
    auto world = ServiceWorld { *guest };
    for ([[maybe_unused]] auto const round: { 1, 2 })
    {
        auto const served = world.ask(Asked { .target = "/" });
        CHECK(served.status == 200);
        CHECK(fieldOf(served.fields, "content-type") == "text/plain");
        CHECK(served.body == "hey\n");
    }
    CHECK(world.ask(Asked { .target = "/whatever" }).status == 404);
    CHECK(world.ask(Asked { .method = "POST", .target = "/whatever", .body = "" }).status == 405);
}

TEST_CASE("Service.echoStreamsBody")
{
    auto const guest = suiteGuest("http-service-echo");
    if (!guest)
        SKIP(NotFetched);
    auto world = ServiceWorld { *guest };
    auto body = std::string {};
    for (auto const at: std::views::iota(std::size_t { 0 }, std::size_t { 1024 } * 1024))
        body.push_back(static_cast<char>('a' + (at % 26)));
    auto const served = world.ask(Asked { .method = "POST", .target = "/echo", .body = body });
    CHECK(served.status == 200);
    CHECK(fieldOf(served.fields, "content-type") == "application/octet-stream");
    CHECK(served.body.size() == body.size());
    CHECK(served.body == body);
    auto const empty = world.ask(Asked { .method = "POST", .target = "/echo", .body = "" });
    CHECK(empty.status == 200);
    CHECK(empty.body.empty());
    auto const reflected =
        world.ask(Asked { .target = "/reflect-header", .fields = { { "x-echo", "ping" } } });
    CHECK(reflected.status == 200);
    CHECK(fieldOf(reflected.fields, "x-echoed") == "ping");
}

TEST_CASE("Service.schemeAndAuthoritySet")
{
    auto const guest = suiteGuest("http-service-uri");
    if (!guest)
        SKIP(NotFetched);
    auto world = ServiceWorld { *guest };
    // The guest asserts that the request's scheme and authority are set, and answers 200.
    CHECK(world.ask(Asked { .target = "/whoami" }).status == 200);
}

namespace
{

/// A lease that takes its store's whole stream budget at the end of the first turn of the guest that finds it
/// free after the upstream got the request.
class FillingLease final: public IRequestLease
{
  public:
    /// @param stores Made the store (outlives it).
    /// @param upstream Gets the request (outlives it).
    FillingLease(StoreFactory const& stores, TestServer const& upstream) noexcept:
        _stores { &stores }, _upstream { &upstream }
    {
    }

    void responseEnded(std::chrono::milliseconds /*grace*/) noexcept override {}
    void turnStarted() noexcept override {}

    void turnEnded() noexcept override
    {
        if (_taken || _upstream->seen.empty())
            return;
        _taken = isoline::wasi::reservePump(_stores->streamBytes, isoline::wasi::http::BodyHeldBytes);
    }

    /// Whether it took the budget.
    [[nodiscard]] bool hasFilled() const noexcept { return _taken != nullptr; }

  private:
    StoreFactory const* _stores;
    TestServer const* _upstream;
    isoline::wasi::PumpReserve _taken {};
};

/// A lease that counts what the handler tells it.
class CountingLease final: public IRequestLease
{
  public:
    void responseEnded(std::chrono::milliseconds grace) noexcept override
    {
        ++ended;
        lastGrace = grace;
    }

    void turnStarted() noexcept override
    {
        ++turns;
        ++open;
        if (loop == nullptr || std::exchange(_isAsked, true))
            return;
        loop->post([this, asked = turns] {
            _isAsked = false;
            longestWait = std::max(longestWait, turns - asked);
        });
    }

    void turnEnded() noexcept override { --open; }

    [[nodiscard]] GraceEnd graceEnd() const noexcept override
    {
        return end.value_or(IRequestLease::graceEnd());
    }

    std::optional<GraceEnd> end {};             ///< Who ends the grace; none: as a lease that does not say.
    std::size_t ended = 0;                      ///< responseEnded()'s calls.
    std::size_t turns = 0;                      ///< turnStarted()'s calls.
    int open = 0;                               ///< The turns begun and not yet ended.
    std::chrono::milliseconds lastGrace { -1 }; ///< The grace it was last told.
    core::net::EventLoop* loop = nullptr;       ///< Is asked for a turn again and again, where there is one.
    std::size_t longestWait = 0;                ///< The most turns of the store the loop waited for its own.

  private:
    bool _isAsked = false; ///< Whether the loop has yet to have the turn it was asked for.
};

/// Waits, on @p world's loop and at most two seconds, until @p done holds.
template <typename Predicate>
[[nodiscard]] bool eventually(ServiceWorld& world, Predicate done)
{
    auto const wait = [](ServiceWorld* on, Predicate until) -> core::async::Task<void> {
        while (!until())
            co_await on->loop.delay(std::chrono::milliseconds { 1 });
    };
    return core::net::testing::blockOnWithin(
        world.loop, wait(&world, done), std::chrono::milliseconds { 2000 });
}

} // namespace

// A store the factory refuses is answered with the refusal's status: `serve`'s 503 when it has no room (Task
// 16).
TEST_CASE("Service.refusedStoreStatus")
{
    auto world = ServiceWorld { componentBytes(HttpServiceGuest) };
    world.stores().refusal = StoreRefusal { .status = 503, .reason = "full" };
    CHECK(world.ask(Asked { .target = "/ok" }).status == 503);
}

// A request whose head does not fit WasiLimits::maxHttpHostBytes never reaches the guest; the next one, in a
// store of its own, does.
TEST_CASE("Service.aHeadPastTheStoresHttpBytesIsAnswered500")
{
    auto world = ServiceWorld { componentBytes(HttpServiceGuest) };
    world.stores().limits.maxHttpHostBytes = 4096;
    auto const wide =
        world.ask(Asked { .target = "/ok", .fields = { { "x-wide", std::string(8192, 'v') } } });
    CHECK(wide.status == 500);
    CHECK_FALSE(reachedHandle(world.log.lines(), "export"));
    CHECK(world.ask(Asked { .target = "/ok" }).status == 200);
}

// A response whose body the store's streams have no room for is answered 500, its head not sent.
TEST_CASE("Service.aBodyPastTheStoresStreamBytesIsAnswered500")
{
    auto world = ServiceWorld { componentBytes(HttpServiceGuest) };
    world.stores().limits.maxStreamHostBytes = isoline::wasi::http::BodyHeldBytes - 1;
    CHECK(world.ask(Asked { .target = "/ok" }).status == 500);
    world.stores().limits.maxStreamHostBytes = isoline::wasi::http::BodyHeldBytes;
    auto const served = world.ask(Asked { .target = "/ok" });
    CHECK(served.status == 200);
    CHECK(served.body == "ok\n");
}

// So is a response whose body a middleware forwards, where other streams took the room meanwhile: its
// request needed as much and gave it back.
TEST_CASE("Middleware.aBodyPastTheStoresStreamBytesIsAnswered500")
{
    auto world = ServiceWorld { componentBytes(HttpMiddlewareGuest) };
    auto const upstream = TestServer { world.loop, Reply { .status = 201, .body = "upstream" } };
    auto const authority = "127.0.0.1:" + std::to_string(upstream.port());
    world.stores().limits.maxStreamHostBytes = isoline::wasi::http::BodyHeldBytes;
    auto const lease = std::make_shared<FillingLease>(world.stores(), upstream);
    world.stores().lease = lease;
    CHECK(world.handle(Asked {}, authority).status == 500);
    CHECK(upstream.seen.size() == 1); // the request went out: it is the response there was no room for
    CHECK(lease->hasFilled());
    world.stores().lease.reset();
    auto const served = world.handle(Asked {}, authority);
    CHECK(served.status == 201);
    CHECK(served.body == "upstream");
}

// The lease hears the response's end, with the grace, and outlives the store, which goes once the guest's
// task ended.
TEST_CASE("Service.leaseOutlivesStore")
{
    auto lease = std::make_shared<CountingLease>();
    auto world = ServiceWorld { componentBytes(HttpServiceGuest),
                                policyOf({ "127.0.0.0/8:*" }),
                                ServiceOptions { .postResponseGrace = std::chrono::milliseconds { 5000 } } };
    world.stores().lease = lease;
    CHECK(world.ask(Asked { .target = "/ok" }).status == 200);
    world.stores().lease.reset();
    CHECK(eventually(world, [&lease] { return lease.use_count() == 1; }));
    CHECK(lease->ended == 1);
    CHECK(lease->lastGrace == std::chrono::milliseconds { 5000 });
}

// Every call into the store that runs its guest (`handle`'s start, each tick, before the head and after it)
// is one turn the lease hears begin and end: `serve`'s watchdog stops the other stores' deadlines while it
// lasts.
TEST_CASE("Service.leaseHearsEveryTurn")
{
    auto lease = std::make_shared<CountingLease>();
    auto world = ServiceWorld { componentBytes(HttpServiceGuest) };
    world.stores().lease = lease;
    auto const served = world.ask(Asked { .target = "/ok" });
    CHECK(served.status == 200);
    CHECK(served.body == "ok\n");
    world.stores().lease.reset();
    CHECK(eventually(world, [&lease] { return lease.use_count() == 1; }));
    // The start, at least one tick to the head, and the body's.
    CHECK(lease->turns >= 3);
    CHECK(lease->open == 0);
}

// A guest that is always ready leaves the loop its turns, before its response and after it: the other
// connections are served on the same loop.
TEST_CASE("Service.aGuestThatIsAlwaysReadyDoesNotStarveTheLoop")
{
    constexpr auto Yields = std::size_t { 1'000 };
    auto text = std::string { HttpServiceGuest };
    auto const replace = [&text](std::string_view from, std::string const& to) {
        auto const at = text.find(from);
        REQUIRE(at != std::string::npos);
        text.replace(at, from.size(), to);
    };
    auto const yields =
        std::format("(local.set $which (i32.const {}))\n"
                    "(loop $more (drop (call $yield))\n"
                    "  (br_if $more (local.tee $which (i32.sub (local.get $which) (i32.const 1)))))",
                    Yields);
    replace("(core func $set-new ", "(core func $yield (canon thread.yield)) (core func $set-new ");
    replace(R"((import "" "set-new")",
            R"((import "" "yield" (func $yield (result i32))) (import "" "set-new")");
    replace(R"((export "set-new")", R"((export "yield" (func $yield)) (export "set-new")");
    replace("(local.set $pair (call $s-new))\n      (local.set $body-in",
            yields + "(local.set $pair (call $s-new))\n      (local.set $body-in");
    replace("(if (i32.eq (local.get $which) (i32.const 108)) (then (call $forever)))", yields);
    auto const lease = std::make_shared<CountingLease>();
    // The store goes on for that long after the response.
    auto world = ServiceWorld { componentBytes(text),
                                policyOf({ "127.0.0.0/8:*" }),
                                ServiceOptions { .postResponseGrace = std::chrono::seconds { 2 } } };
    lease->loop = &world.loop;
    world.stores().lease = lease;
    auto const served = world.ask(Asked { .target = "/ok" });
    CHECK(served.status == 200);
    CHECK(served.body == "ok\n");
    CHECK(eventually(world, [&lease] { return lease->turns >= 2 * Yields; }));
    // The drives let the store run at most 64 times in a row.
    CHECK(lease->longestWait > 0);
    CHECK(lease->longestWait < 200);
    lease->loop = nullptr;
}

// A lease that ends the grace keeps the store past it by the loop's clock, which other stores' turns use up
// too.
TEST_CASE("Service.leaseEndsTheGrace")
{
    auto lease = std::make_shared<CountingLease>();
    lease->end = GraceEnd::ByLease;
    auto world = ServiceWorld { componentBytes(HttpServiceGuest),
                                policyOf({ "127.0.0.0/8:*" }),
                                ServiceOptions { .postResponseGrace = std::chrono::milliseconds { 1 } } };
    world.stores().lease = lease;
    CHECK(world.ask(Asked { .target = "/linger" }).status == 200);
    world.stores().lease.reset();
    auto const pause = [](ServiceWorld* on) -> core::async::Task<void> {
        co_await on->loop.delay(std::chrono::milliseconds { 100 });
    };
    REQUIRE(core::net::testing::blockOnWithin(world.loop, pause(&world), std::chrono::milliseconds { 2000 }));
    CHECK(lease->ended == 1);
    CHECK(lease.use_count() > 1);
    // Left to the loop's clock, by which the grace is over.
    lease->end = GraceEnd::ByLoop;
    CHECK(eventually(world, [&lease] { return lease.use_count() == 1; }));
}

// A forwarded body ends with its store, whatever its upstream does: once the store is interrupted, the wait
// for the upstream is cut off, the store goes and the upstream's connection is closed.
TEST_CASE("Middleware.aStalledUpstreamEndsWithTheStore")
{
    for (auto const start: { StalledServer::InBody, StalledServer::InTrailers })
    {
        CAPTURE(start);
        auto lease = std::make_shared<CountingLease>();
        auto world = ServiceWorld { componentBytes(HttpMiddlewareGuest) };
        auto const upstream = StalledServer { world.loop, start };
        world.stores().lease = lease;
        // All the upstream sends is here, and the next read waits for more.
        auto const interrupt = [&world] {
            world.loop.spawn([](ServiceWorld* on) -> core::async::Task<void> {
                co_await on->loop.delay(std::chrono::milliseconds { 10 });
                on->stores().interrupter->interrupt();
            }(&world));
        };
        auto const served = world.handle(Asked { .onChunk = interrupt }, upstream.authority());
        CHECK(served.status == 200);
        CHECK(served.body == "partial");
        CHECK(served.bodyError.has_value());
        world.stores().lease.reset();
        CHECK(eventually(world, [&lease] { return lease.use_count() == 1; }));
        CHECK(eventually(world, [&upstream] { return upstream.ended() == 1; }));
    }
}

// A guest task that never ends after the response keeps its store for the grace, and no longer (D9).
TEST_CASE("Service.lingeringStoreEndsAfterGrace")
{
    auto lease = std::make_shared<CountingLease>();
    auto world = ServiceWorld { componentBytes(HttpServiceGuest),
                                policyOf({ "127.0.0.0/8:*" }),
                                ServiceOptions { .postResponseGrace = std::chrono::milliseconds { 300 } } };
    world.stores().lease = lease;
    auto const served = world.ask(Asked { .target = "/linger" });
    CHECK(served.status == 200);
    CHECK(served.body == "ok\n");
    world.stores().lease.reset();
    // Within the grace, the store (which holds the lease) still lives; after it, it is gone.
    auto const pause = [](ServiceWorld* on) -> core::async::Task<void> {
        co_await on->loop.delay(std::chrono::milliseconds { 100 });
    };
    REQUIRE(core::net::testing::blockOnWithin(world.loop, pause(&world), std::chrono::milliseconds { 2000 }));
    CHECK(lease.use_count() > 1);
    CHECK(eventually(world, [&lease] { return lease.use_count() == 1; }));
}
