// SPDX-License-Identifier: Apache-2.0
// wasi:http/client#send from a real guest (P14b Tasks 12–13): the guest's own body stream and trailers future
// fed to the connection (feedChannel()), the response's body read back by the guest through `consume-body`
// (consumeBody()), and the results and trailers futures of both ends resolved, against a loopback server.

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/wasi/Pump.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/http/testing/ClientWorld.hpp>
#include <isoline/wasi/http/testing/HttpClientGuest.hpp>
#include <isoline/wasi/http/testing/StalledServer.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

using namespace isoline::wasi::http;
using isoline::wasi::http::testing::ClientDeadline;
using isoline::wasi::http::testing::ClientWorld;
using isoline::wasi::http::testing::HttpClientGuest;
using isoline::wasi::http::testing::HttpErrorBit;
using isoline::wasi::http::testing::policyOf;
using isoline::wasi::http::testing::Reply;
using isoline::wasi::http::testing::StalledServer;
using isoline::wasi::http::testing::TestServer;
using isoline::wasi::testing::CallEnd;
using isoline::wasi::testing::DrivenCall;

namespace
{

namespace api = isoline::component::api;

/// The HTTP client guest in a store of @p world's WasiHost, wasi:http defined: its calls driven over the real
/// loop until they return (bounded).
class HttpGuest
{
  public:
    /// @param world Its loop and its WasiHost (outlives it).
    /// @param limits The store's WASI limits.
    explicit HttpGuest(ClientWorld& world, isoline::wasi::WasiLimits limits = {}): _world { &world }
    {
        namespace fixtures = isoline::component::runtime::testing;
        _component.emplace(_harness.load(
            isoline::wasi::testing::componentBytes(HttpClientGuest),
            api::ComponentConfig {
                .features = fixtures::asyncOptions(isoline::api::ExecutionEngine::Reference)
                                .features.with(isoline::component::ComponentFeature::MoreAsyncBuiltins) }));
        REQUIRE(world.http().define(_linker).has_value());
        auto context = world.fixture.run(isoline::wasi::WasiContext::create(
            world.fixture.services(), isoline::wasi::Grants {}, limits, nullptr));
        REQUIRE(context.has_value());
        _store = std::make_unique<api::ComponentStore>(
            _harness.engine, _harness.allocator, api::ComponentConfig {}, std::move(*context));
        _instance.emplace(api::testing::instanceOf(_store->instantiate(*_component, _linker)));
    }

    HttpGuest(HttpGuest const&) = delete;
    HttpGuest& operator=(HttpGuest const&) = delete;
    HttpGuest(HttpGuest&&) = delete;
    HttpGuest& operator=(HttpGuest&&) = delete;

    ~HttpGuest()
    {
        _pending.reset();
        _instance.reset();
        _store.reset();
    }

    /// Calls @p name with the arguments @p build writes, which drive() then moves on.
    /// @return Nothing; or how the call failed before it first waited.
    [[nodiscard]] std::expected<void, api::ComponentCallError> start(
        std::string_view name,
        std::function<void(isoline::component::canonical::ValueBuilder&)> const& build =
            [](isoline::component::canonical::ValueBuilder&) {})
    {
        auto const function = api::testing::lookup(*_instance, name);
        REQUIRE(function.has_value());
        auto builder = _instance->argumentsFor(*function);
        REQUIRE(builder.has_value());
        build(*builder);
        auto const built = builder->finish();
        REQUIRE(built.has_value());
        auto pending = _store->callAsync(*function, *built);
        if (!pending)
            return std::unexpected { std::move(pending.error()) };
        _pending.emplace(std::move(*pending));
        return {};
    }

    /// Calls @p name with the arguments @p build writes, and drives it to its end, or to the deadline.
    /// @return How the call stands then; Failed also where it failed before it first waited.
    [[nodiscard]] DrivenCall run(
        std::string_view name,
        std::function<void(isoline::component::canonical::ValueBuilder&)> const& build =
            [](isoline::component::canonical::ValueBuilder&) {})
    {
        if (!start(name, build))
            return DrivenCall { .end = CallEnd::Failed };
        auto const deadline = std::chrono::steady_clock::now() + ClientDeadline;
        auto driven = drive();
        while (driven.end == CallEnd::Blocked && std::chrono::steady_clock::now() < deadline)
        {
            std::ignore = _world->loop.runOnce(std::chrono::milliseconds { 5 });
            driven = drive();
        }
        return driven;
    }

    /// Calls @p name with the arguments @p build writes, and drives it until it returns: its u32.
    [[nodiscard]] uint32_t call(
        std::string_view name,
        std::function<void(isoline::component::canonical::ValueBuilder&)> const& build =
            [](isoline::component::canonical::ValueBuilder&) {})
    {
        auto const driven = run(name, build);
        REQUIRE(driven.end == CallEnd::Returned);
        REQUIRE(driven.value.has_value());
        return *driven.value;
    }

    /// POSTs @p total bytes of the guest's pattern to @p authority.
    [[nodiscard]] uint32_t post(std::string const& authority, uint32_t total)
    {
        return call("post", [&](isoline::component::canonical::ValueBuilder& builder) {
            builder.string(authority);
            builder.scalar(total);
        });
    }

    /// Turns the store and the loop until neither moves; how the call stands then.
    [[nodiscard]] DrivenCall drive()
    {
        auto idleRounds = 0;
        for ([[maybe_unused]] auto const round: std::views::iota(0, 100'000))
        {
            auto moved = std::size_t { 0 };
            auto const ticked = _store->tick();
            if (ticked && *ticked == api::TickResult::Ran)
                ++moved;
            moved += _world->loop.runUntilIdle();
            idleRounds = moved == 0 ? idleRounds + 1 : 0;
            if (idleRounds >= 3)
                break;
        }
        switch (_pending->state())
        {
            case api::PendingState::Running: return DrivenCall { .end = CallEnd::Blocked };
            case api::PendingState::Returned: break;
            case api::PendingState::Cancelled:
            case api::PendingState::Failed: return DrivenCall { .end = CallEnd::Failed };
        }
        auto results = _pending->takeResults();
        REQUIRE(results.has_value());
        return DrivenCall { .end = CallEnd::Returned, .value = results->root(0).scalar<uint32_t>() };
    }

  private:
    ClientWorld* _world;
    api::testing::ApiHarness _harness {};
    api::Linker _linker { api::ComponentConfig {} };
    std::optional<api::Component> _component {};
    std::unique_ptr<api::ComponentStore> _store {};
    std::optional<api::ComponentInstance> _instance {};
    std::optional<api::PendingCall> _pending {};
};

/// The guest's pattern of @p total bytes: byte i is i mod 251.
[[nodiscard]] std::string patternOf(std::size_t total)
{
    auto bytes = std::string {};
    for (auto const at: std::views::iota(std::size_t { 0 }, total))
        bytes.push_back(static_cast<char>(at % 251));
    return bytes;
}

/// The sum of @p text's bytes, as the guest sums them.
[[nodiscard]] uint32_t sumOf(std::string_view text)
{
    auto sum = uint32_t { 0 };
    for (auto const character: text)
        sum += static_cast<unsigned char>(character);
    return sum;
}

} // namespace

TEST_CASE("ClientGuest.postAndConsumeBody")
{
    auto world = ClientWorld {};
    auto const answer = patternOf(70'000);
    auto server = TestServer { world.loop, Reply { .status = 201, .body = answer } };
    auto guest = HttpGuest { world };
    constexpr auto Total = uint32_t { 40'000 };
    CHECK(guest.post("127.0.0.1:" + std::to_string(server.port()), Total) == 201);
    REQUIRE(server.seen.size() == 1);
    CHECK(server.seen.front().method == "POST");
    CHECK(server.seen.front().target == "/");
    // The guest's body, chunked as it wrote it (no content-length), its trailers ok(none).
    CHECK(server.seen.front().body == patternOf(Total));
    CHECK(server.seen.front().trailers.entries().empty());
    CHECK(guest.call("body-result") == 0);
    // consume-body: the guest reads the whole response body, then its trailers, none.
    CHECK(guest.call("body") == answer.size());
    CHECK(guest.call("sum") == sumOf(answer));
    CHECK(guest.call("trailers") == 0);
}

TEST_CASE("ClientGuest.trailersPastTheStoresHttpBytesFailTheRead")
{
    // The response's head fits WasiLimits::maxHttpHostBytes; its trailers do where they are short.
    auto const trailersOf = [](std::size_t bytes) {
        auto world = ClientWorld {};
        auto server =
            TestServer { world.loop,
                         Reply { .body = "hello", .trailers = { { "x-sum", std::string(bytes, 'v') } } } };
        auto guest = HttpGuest { world, isoline::wasi::WasiLimits { .maxHttpHostBytes = 4096 } };
        REQUIRE(guest.post("127.0.0.1:" + std::to_string(server.port()), 10) == 200);
        CHECK(guest.call("body") == 5);
        return guest.run("trailers");
    };
    auto const fitting = trailersOf(16);
    CHECK(fitting.end == CallEnd::Returned);
    CHECK(fitting.value == 0);
    CHECK(trailersOf(8192).end == CallEnd::Failed);
}

// With room for one stream and no chunk but its own small one, a request's body and a response's pass whole,
// one after the other; with room for none, the send fails.
TEST_CASE("ClientGuest.bodiesAreHeldToTheStreamBudget")
{
    auto const answer = patternOf(20'000);
    {
        auto world = ClientWorld {};
        auto server = TestServer { world.loop, Reply { .status = 201, .body = answer } };
        auto guest = HttpGuest {
            world, isoline::wasi::WasiLimits { .maxStreamHostBytes = isoline::wasi::http::BodyHeldBytes }
        };
        CHECK(guest.post("127.0.0.1:" + std::to_string(server.port()), 10'000) == 201);
        REQUIRE(server.seen.size() == 1);
        CHECK(server.seen.front().body == patternOf(10'000));
        CHECK(guest.call("body") == answer.size());
        CHECK(guest.call("sum") == sumOf(answer));
        CHECK(guest.call("trailers") == 0);
    }
    auto world = ClientWorld {};
    auto server = TestServer { world.loop, Reply {} };
    auto guest = HttpGuest {
        world, isoline::wasi::WasiLimits { .maxStreamHostBytes = isoline::wasi::http::BodyHeldBytes - 1 }
    };
    CHECK(guest.post("127.0.0.1:" + std::to_string(server.port()), 10)
          == (HttpErrorBit | caseIndexOf<ErrorCode>("internal-error")));
}

TEST_CASE("ClientGuest.deniedDestinationResolvesBodyResult")
{
    auto world = ClientWorld { policyOf({ "127.0.0.1:1" }) };
    auto server = TestServer { world.loop, Reply {} };
    auto guest = HttpGuest { world };
    auto const sent = guest.post("127.0.0.1:" + std::to_string(server.port()), 1'000);
    CHECK(sent == (HttpErrorBit | caseIndexOf<ErrorCode>("destination-IP-prohibited")));
    CHECK(server.accepts == 0);
    // The request's result future carries the same error.
    CHECK(guest.call("body-result") == (1 | (caseIndexOf<ErrorCode>("destination-IP-prohibited") << 8)));
}

// A store that goes while its guest reads a body takes the read with it: the wait for a silent server ends,
// and its connection is closed, long before the read's own deadline (600 s).
TEST_CASE("ClientGuest.aReadOfAStalledBodyEndsWithTheStore")
{
    auto world = ClientWorld {};
    auto const server = StalledServer { world.loop, StalledServer::InBody };
    auto const turnUntil = [&world](std::chrono::milliseconds limit, auto const& done) {
        auto const deadline = std::chrono::steady_clock::now() + limit;
        while (!done() && std::chrono::steady_clock::now() < deadline)
            std::ignore = world.loop.runOnce(std::chrono::milliseconds { 5 });
        return done();
    };
    {
        auto guest = HttpGuest { world };
        REQUIRE(guest.post(server.authority(), 10) == 200);
        REQUIRE(guest.start("body").has_value());
        // It takes what the server sent, and waits for more.
        std::ignore = turnUntil(std::chrono::milliseconds { 100 },
                                [&guest] { return guest.drive().end != CallEnd::Blocked; });
        REQUIRE(guest.drive().end == CallEnd::Blocked);
        CHECK(server.ended() == 0);
    }
    CHECK(turnUntil(std::chrono::seconds { 2 }, [&server] { return server.ended() == 1; }));
}
