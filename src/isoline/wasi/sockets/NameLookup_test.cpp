// SPDX-License-Identifier: Apache-2.0
// wasi:sockets/ip-name-lookup (P14b Task 6): an IP literal is answered without a lookup; a name is made ASCII
// (the `wasi` profile), passes the lookup rules in the policed resolver, and its answer comes back
// deduplicated and without IPv4-mapped addresses; failures map by LookupErrorRows; a context's pending
// lookups are capped; a cancelled subtask stops its lookup.

#include <core/async/StopToken.hpp>
#include <core/async/Task.hpp>
#include <core/async/ThreadPoolExecutor.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/ExecutorAddressResolver.hpp>
#include <core/net/IAsyncAddressResolver.hpp>
#include <core/net/IpSocketAddress.hpp>
#include <core/net/NetError.hpp>
#include <core/net/SocketAddress.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/api/Bindings.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/policy/NetworkPolicy.hpp>
#include <isoline/wasi/policy/PolicedResolver.hpp>
#include <isoline/wasi/sockets/ErrorMapping.hpp>
#include <isoline/wasi/sockets/HostNameLookup.hpp>
#include <isoline/wasi/testing/Wasi029Guest.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

using namespace isoline::wasi;
namespace api = isoline::component::api;
namespace lookup = isoline::wasi::generated::sockets::ipNameLookup;
using core::net::NetErrorCode;
using isoline::wasi::testing::GuestRig;
using isoline::wasi::testing::WasiFixture;
using namespace std::chrono_literals;

namespace
{

/// What resolve-addresses answers.
using Answer = std::expected<std::vector<lookup::IpAddress>, lookup::ErrorCode>;

/// The WIT IPv4 address @p a.@p b.@p c.@p d.
[[nodiscard]] lookup::IpAddress witV4(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
    return api::typed::Case<"ipv4", generated::sockets::types::Ipv4Address> { { a, b, c, d } };
}

/// The WIT IPv6 address of @p segments.
[[nodiscard]] lookup::IpAddress witV6(std::array<uint16_t, 8> const& segments)
{
    auto const& s = segments;
    return api::typed::Case<"ipv6", generated::sockets::types::Ipv6Address> {
        { s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7] }
    };
}

/// The endpoint of IPv4 @p a.@p b.@p c.@p d at port 0.
[[nodiscard]] core::net::ResolvedEndpoint endpointV4(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
    return core::net::toEndpoint(
        core::net::IpSocketAddress { .address = core::net::Ipv4Address { .octets = { a, b, c, d } } });
}

/// The endpoint of IPv6 @p segments at port 0.
[[nodiscard]] core::net::ResolvedEndpoint endpointV6(std::array<uint16_t, 8> const& segments)
{
    return core::net::toEndpoint(
        core::net::IpSocketAddress { .address = core::net::Ipv6Address { .segments = segments } });
}

/// A resolver that answers names from a script, fails the others with a set error, or parks every lookup on
/// the loop (until its flow is stopped) while told to.
class ScriptedResolver final: public core::net::IAsyncAddressResolver
{
  public:
    [[nodiscard]] core::async::Task<core::net::ResolveResult> resolve(std::string host,
                                                                      std::uint16_t /*port*/,
                                                                      core::net::EventLoop* loop) override
    {
        _hosts.push_back(host);
        if (_isParking && loop != nullptr)
        {
            ++_parked;
            auto const leaving = Leaving { &_parked, &_stopped };
            co_await loop->delay(24h);
        }
        if (auto const found = _answers.find(host); found != _answers.end())
            co_return found->second;
        co_return std::unexpected { core::net::makeNetError(_failure, 0, "scripted") };
    }

    /// Answers @p host with @p endpoints.
    void answer(std::string host, std::vector<core::net::ResolvedEndpoint> endpoints)
    {
        _answers.insert_or_assign(std::move(host), std::move(endpoints));
    }

    /// Fails every name without an answer with @p code.
    void failWith(NetErrorCode code) noexcept { _failure = code; }

    /// Parks every lookup from now on.
    void park() noexcept { _isParking = true; }

    /// Answers every lookup at once from now on.
    void stopParking() noexcept { _isParking = false; }

    /// The names asked for.
    [[nodiscard]] std::vector<std::string> const& hosts() const noexcept { return _hosts; }

    /// The lookups parked now.
    [[nodiscard]] std::size_t parked() const noexcept { return _parked; }

    /// The parked lookups that ended stopped.
    [[nodiscard]] std::size_t stopped() const noexcept { return _stopped; }

  private:
    /// Counts a parked lookup out, and as stopped when it unwinds.
    struct Leaving
    {
        Leaving(std::size_t* parkedCount, std::size_t* stoppedCount) noexcept:
            parked { parkedCount }, stopped { stoppedCount }
        {
        }
        std::size_t* parked;
        std::size_t* stopped;
        Leaving(Leaving const&) = delete;
        Leaving& operator=(Leaving const&) = delete;
        Leaving(Leaving&&) = delete;
        Leaving& operator=(Leaving&&) = delete;
        ~Leaving()
        {
            --*parked;
            if (std::uncaught_exceptions() > 0)
                ++*stopped;
        }
    };

    std::map<std::string, std::vector<core::net::ResolvedEndpoint>, std::less<>> _answers;
    NetErrorCode _failure = NetErrorCode::NameNotFound;
    std::vector<std::string> _hosts;
    std::size_t _parked = 0;
    std::size_t _stopped = 0;
    bool _isParking = false;
};

/// A lookup host over @p fixture's services and its guest's store.
class LookupRig
{
  public:
    explicit LookupRig(WasiFixture& fixture, WasiLimits limits = {}):
        _fixture { &fixture },
        _rig { fixture, isoline::wasi::testing::Wasi029Guest, {}, limits },
        _context { _rig.store() },
        _host { fixture.services(), limits }
    {
    }

    /// Starts resolve-addresses of @p name, without driving it.
    [[nodiscard]] core::async::Task<api::typed::HostResult<Answer>> start(std::string name)
    {
        return _host.resolveAddresses(api::typed::HostCall { _context }, std::move(name));
    }

    /// Resolves @p name, driving the loop until the call ends.
    [[nodiscard]] Answer resolve(std::string name)
    {
        auto task = start(std::move(name));
        task.handle().resume();
        std::ignore = _fixture->loop().drain();
        REQUIRE(task.done());
        auto result = task.result();
        REQUIRE(result.has_value());
        return std::move(*result);
    }

  private:
    WasiFixture* _fixture;
    GuestRig _rig;
    api::HostComponentContext _context;
    sockets::HostNameLookup _host;
};

/// The error case @p answer failed with.
[[nodiscard]] std::string_view caseOf(Answer const& answer)
{
    REQUIRE_FALSE(answer.has_value());
    return std::visit([](auto const& error) { return std::decay_t<decltype(error)>::Label; }, answer.error());
}

/// The policy that admits the lookups @p names.
[[nodiscard]] policy::NetworkPolicy lookupsOf(std::vector<std::string_view> const& names)
{
    auto rules = std::vector<policy::LookupRule> {};
    for (auto const name: names)
    {
        auto rule = policy::parseLookupRule(name);
        REQUIRE(rule.has_value());
        rules.push_back(*rule);
    }
    return policy::NetworkPolicy { {}, std::move(rules) };
}

} // namespace

TEST_CASE("NameLookup.literalWithoutLookup")
{
    // The fixture's resolver refuses every lookup: a literal never reaches it.
    auto fixture = WasiFixture {};
    auto rig = LookupRig { fixture };
    CHECK(rig.resolve("127.0.0.1") == Answer { std::vector { witV4(127, 0, 0, 1) } });
    CHECK(rig.resolve("::1") == Answer { std::vector { witV6({ 0, 0, 0, 0, 0, 0, 0, 1 }) } });
    CHECK(rig.resolve("[fe80::2]") == Answer { std::vector { witV6({ 0xfe80, 0, 0, 0, 0, 0, 0, 2 }) } });
    CHECK(fixture.refusingResolver().lookups() == 0);
    // Brackets hold an IPv6 address only: an IPv4 one in them is no literal, and no name either.
    CHECK_FALSE(rig.resolve("[127.0.0.1]").has_value());
}

TEST_CASE("NameLookup.answersDeduplicatedWithoutMapped")
{
    auto fixture = WasiFixture {};
    auto inner = ScriptedResolver {};
    inner.answer("host.example",
                 { endpointV4(192, 0, 2, 1),
                   endpointV6({ 0, 0, 0, 0, 0, 0xffff, 0xc000, 0x0202 }),
                   endpointV6({ 0x2001, 0xdb8, 0, 0, 0, 0, 0, 1 }),
                   endpointV4(192, 0, 2, 1) });
    auto gate = policy::LookupGate { 8 };
    auto const resolver = policy::makePolicedResolver(inner, lookupsOf({ "*.example" }), gate);
    fixture.useResolver(*resolver);
    auto rig = LookupRig { fixture };
    CHECK(rig.resolve("Host.Example")
          == Answer { std::vector { witV4(192, 0, 2, 1), witV6({ 0x2001, 0xdb8, 0, 0, 0, 0, 0, 1 }) } });
    CHECK(inner.hosts() == std::vector<std::string> { "host.example" });
}

// A Unicode name reaches the resolver as its IDNA ASCII form (core::text, the `wasi` profile).
TEST_CASE("NameLookup.idnaApplied")
{
    auto fixture = WasiFixture {};
    auto inner = ScriptedResolver {};
    auto gate = policy::LookupGate { 8 };
    auto const resolver = policy::makePolicedResolver(inner, lookupsOf({ "*.example" }), gate);
    fixture.useResolver(*resolver);
    auto rig = LookupRig { fixture };
    std::ignore = rig.resolve("bücher.example");
    CHECK(inner.hosts() == std::vector<std::string> { "xn--bcher-kva.example" });
}

TEST_CASE("NameLookup.nonStrictNamesPass")
{
    auto fixture = WasiFixture {};
    auto inner = ScriptedResolver {};
    auto gate = policy::LookupGate { 8 };
    auto const resolver = policy::makePolicedResolver(inner, lookupsOf({ "*.example" }), gate);
    fixture.useResolver(*resolver);
    auto rig = LookupRig { fixture };
    std::ignore = rig.resolve("_dmarc.example");
    std::ignore = rig.resolve("r3---sn-abc.example");
    CHECK(inner.hosts() == std::vector<std::string> { "_dmarc.example", "r3---sn-abc.example" });
}

TEST_CASE("NameLookup.invalidNameIsInvalidArgument")
{
    auto fixture = WasiFixture {};
    auto rig = LookupRig { fixture };
    auto const longest = std::string(63, 'a') + "." + std::string(63, 'b') + "." + std::string(63, 'c') + "."
                         + std::string(62, 'd');
    for (auto const& name: { std::string { "a..b" },
                             std::string { "" },
                             std::string { "a b" },
                             std::string(64, 'a') + ".example",
                             longest })
    {
        INFO(name);
        CHECK(caseOf(rig.resolve(name)) == "invalid-argument");
    }
    CHECK(fixture.refusingResolver().lookups() == 0);
}

TEST_CASE("NameLookup.deniedIsAccessDenied")
{
    auto fixture = WasiFixture {};
    auto inner = ScriptedResolver {};
    auto gate = policy::LookupGate { 8 };
    auto const resolver = policy::makePolicedResolver(inner, lookupsOf({ "allowed.example" }), gate);
    fixture.useResolver(*resolver);
    auto rig = LookupRig { fixture };
    CHECK(caseOf(rig.resolve("denied.example")) == "access-denied");
    CHECK(inner.hosts().empty());
}

TEST_CASE("NameLookup.errorRows")
{
    auto fixture = WasiFixture {};
    auto inner = ScriptedResolver {};
    fixture.useResolver(inner);
    auto rig = LookupRig { fixture };
    for (auto const& [code, expected]:
         { std::pair { NetErrorCode::NameNotFound, "name-unresolvable" },
           std::pair { NetErrorCode::ResolverTemporaryFailure, "temporary-resolver-failure" },
           std::pair { NetErrorCode::AddressError, "permanent-resolver-failure" },
           std::pair { NetErrorCode::PermissionDenied, "access-denied" },
           std::pair { NetErrorCode::SystemError, "other" } })
    {
        inner.failWith(code);
        CHECK(caseOf(rig.resolve("name.example")) == expected);
    }
    // A name answered with nothing usable is unresolvable.
    inner.answer("mapped.example", { endpointV6({ 0, 0, 0, 0, 0, 0xffff, 0x0102, 0x0304 }) });
    CHECK(caseOf(rig.resolve("mapped.example")) == "name-unresolvable");
}

TEST_CASE("LookupErrorRows.complete")
{
    for (auto const index: std::views::iota(std::size_t { 0 }, sockets::LookupErrorRows.size()))
    {
        INFO(index);
        CHECK(std::to_underlying(sockets::LookupErrorRows[index].from) == index);
    }
    CHECK(sockets::LookupErrorRows.size() == std::to_underlying(NetErrorCode::Last));
}

TEST_CASE("NameLookup.pendingCap")
{
    auto fixture = WasiFixture {};
    auto inner = ScriptedResolver {};
    inner.park();
    fixture.useResolver(inner);
    auto limits = WasiLimits {};
    auto rig = LookupRig { fixture, limits };
    auto stop = core::async::StopSource {};
    auto parked = std::vector<core::async::Task<api::typed::HostResult<Answer>>> {};
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, limits.maxPendingLookups))
    {
        parked.push_back(rig.start("name.example"));
        parked.back().handle().promise().setStopToken(stop.get_token());
        parked.back().handle().resume();
    }
    std::ignore = fixture.loop().drain();
    CHECK(inner.parked() == limits.maxPendingLookups);
    auto const refused = rig.resolve("one-more.example");
    REQUIRE_FALSE(refused.has_value());
    auto const* const other =
        std::get_if<api::typed::Case<"other", std::optional<std::string>>>(&refused.error());
    REQUIRE(other != nullptr);
    CHECK(other->value == std::optional<std::string> { "too many lookups" });
    CHECK(inner.hosts().size() == limits.maxPendingLookups);

    // Stopped, each gives its place back: the next lookup is taken again.
    stop.request_stop();
    std::ignore = fixture.loop().drain();
    CHECK(inner.parked() == 0);
    inner.stopParking();
    inner.answer("again.example", { endpointV4(192, 0, 2, 7) });
    CHECK(rig.resolve("again.example").has_value());
}

TEST_CASE("NameLookup.cancelStopsLookup")
{
    auto fixture = WasiFixture {};
    auto inner = ScriptedResolver {};
    inner.park();
    fixture.useResolver(inner);
    auto rig = LookupRig { fixture };
    auto stop = core::async::StopSource {};
    auto task = rig.start("name.example");
    task.handle().promise().setStopToken(stop.get_token());
    task.handle().resume();
    std::ignore = fixture.loop().drain();
    REQUIRE(inner.parked() == 1);
    stop.request_stop();
    std::ignore = fixture.loop().drain();
    CHECK(inner.parked() == 0);
    CHECK(inner.stopped() == 1);
    CHECK(task.done());
}

TEST_CASE("NameLookup.localhostLoopback")
{
    auto fixture = WasiFixture {};
    auto blocking = core::async::ThreadPoolExecutor { 2 };
    auto system =
        core::net::ExecutorAddressResolver { blocking, std::make_shared<core::net::SystemAddressResolver>() };
    auto gate = policy::LookupGate { 2 };
    auto const resolver = policy::makePolicedResolver(system, lookupsOf({ "localhost" }), gate);
    fixture.useResolver(*resolver);
    auto rig = LookupRig { fixture };
    auto task = rig.start("localhost");
    task.handle().resume();
    for ([[maybe_unused]] auto const turn: std::views::iota(0, 5'000))
    {
        std::ignore = fixture.loop().drain();
        if (task.done())
            break;
        std::this_thread::sleep_for(1ms);
    }
    REQUIRE(task.done());
    auto const& result = task.result();
    REQUIRE(result.has_value());
    REQUIRE(result->has_value());
    auto const loopback = std::ranges::any_of(**result, [](lookup::IpAddress const& address) {
        return address == witV4(127, 0, 0, 1) || address == witV6({ 0, 0, 0, 0, 0, 0, 0, 1 });
    });
    CHECK(loopback);
}
