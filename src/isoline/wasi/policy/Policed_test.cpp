// SPDX-License-Identifier: Apache-2.0
// The policed seams (P14b D2, D3, Task 5): the socket factory checks bind, connect, listen and send on the
// objects it returns, before the operating system is asked; the resolver refuses denied names, drops
// IPv4-mapped answers and holds lookups to a shared FIFO gate, so that a stalled getaddrinfo never takes the
// whole blocking pool.

#include <core/async/ResumeOn.hpp>
#include <core/async/SyncRun.hpp>
#include <core/async/Task.hpp>
#include <core/async/ThreadPoolExecutor.hpp>
#include <core/async/WhenAll.hpp>
#include <core/async/WhenAny.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/ExecutorAddressResolver.hpp>
#include <core/net/IAsyncAddressResolver.hpp>
#include <core/net/IoBackend.hpp>
#include <core/net/IpSocketAddress.hpp>
#include <core/net/NetError.hpp>
#include <core/net/SocketAddress.hpp>
#include <core/net/testing/CoroTestSupport.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/wasi/policy/NetworkPolicy.hpp>
#include <isoline/wasi/policy/PolicedResolver.hpp>
#include <isoline/wasi/policy/PolicedSocketFactory.hpp>

using namespace isoline::wasi::policy;
using core::net::AddressFamily;
using core::net::IpSocketAddress;
using core::net::Ipv4Address;
using core::net::Ipv6Address;
using core::net::NetErrorCode;
using core::net::ResolvedEndpoint;
using namespace std::chrono_literals;

namespace
{

/// The IPv4 socket address @p a.@p b.@p c.@p d:@p port.
[[nodiscard]] IpSocketAddress v4(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port)
{
    return IpSocketAddress { .address = Ipv4Address { .octets = { a, b, c, d } }, .port = port };
}

/// The endpoint of @p address.
[[nodiscard]] ResolvedEndpoint endpointOf(IpSocketAddress const& address)
{
    return core::net::toEndpoint(address);
}

/// The policy of @p rules, each an operation and its rule's text; each must parse.
[[nodiscard]] NetworkPolicy policyOf(std::vector<std::pair<NetworkOperation, std::string_view>> const& rules)
{
    auto parsed = std::vector<NetworkRule> {};
    for (auto const& [operation, text]: rules)
    {
        auto rule = parseNetworkRule(operation, text);
        REQUIRE(rule.has_value());
        parsed.push_back(*rule);
    }
    return NetworkPolicy { std::move(parsed), {} };
}

/// A real loop over the platform's backend, and the backend it owns.
struct NativeLoop
{
    std::unique_ptr<core::net::IoBackend> backend = core::net::makeDefaultBackend();
    core::net::EventLoop loop { *backend };
};

/// An asynchronous resolver that answers every name with the same endpoints, at once, and counts its calls.
class FixedResolver final: public core::net::IAsyncAddressResolver
{
  public:
    explicit FixedResolver(std::vector<ResolvedEndpoint> answer): _answer { std::move(answer) } {}

    [[nodiscard]] core::async::Task<core::net::ResolveResult> resolve(std::string host,
                                                                      std::uint16_t /*port*/,
                                                                      core::net::EventLoop* /*loop*/) override
    {
        _hosts.push_back(std::move(host));
        co_return _answer;
    }

    /// The names it was asked for.
    [[nodiscard]] std::vector<std::string> const& hosts() const noexcept { return _hosts; }

  private:
    std::vector<ResolvedEndpoint> _answer;
    std::vector<std::string> _hosts;
};

/// A blocking resolver that holds every lookup until released, and records how many ran at once.
class HeldResolver final: public core::net::IAddressResolver
{
  public:
    [[nodiscard]] std::expected<std::vector<ResolvedEndpoint>, std::string> resolve(
        std::string_view /*host*/, std::uint16_t port) override
    {
        auto lock = std::unique_lock { _mutex };
        ++_entered;
        ++_running;
        _mostAtOnce = std::max(_mostAtOnce, _running);
        _changed.notify_all();
        _changed.wait(lock, [this] { return _isReleased; });
        --_running;
        return std::vector { endpointOf(v4(127, 0, 0, 1, port)) };
    }

    /// Lets every held lookup, and every later one, return.
    void release()
    {
        {
            auto const guard = std::scoped_lock { _mutex };
            _isReleased = true;
        }
        _changed.notify_all();
    }

    /// The lookups that have started.
    [[nodiscard]] std::size_t entered() const
    {
        auto const guard = std::scoped_lock { _mutex };
        return _entered;
    }

    /// The most lookups that ran at once.
    [[nodiscard]] std::size_t mostAtOnce() const
    {
        auto const guard = std::scoped_lock { _mutex };
        return _mostAtOnce;
    }

  private:
    mutable std::mutex _mutex;
    std::condition_variable _changed;
    std::size_t _entered = 0;
    std::size_t _running = 0;
    std::size_t _mostAtOnce = 0;
    bool _isReleased = false;
};

/// The error code of @p result, or Ok when it succeeded.
template <typename T>
[[nodiscard]] NetErrorCode codeOf(std::expected<T, core::net::NetError> const& result)
{
    return result.has_value() ? NetErrorCode::Ok : result.error().code;
}

} // namespace

TEST_CASE("Policed.socketFactoryRefusesBind")
{
    auto native = NativeLoop {};
    auto const factory = makePolicedSocketFactory(native.loop, NetworkPolicy::denyAll());

    auto tcp = factory->openTcp(AddressFamily::Ipv4);
    REQUIRE(tcp.has_value());
    CHECK(codeOf((*tcp)->bind(endpointOf(v4(127, 0, 0, 1, 0)))) == NetErrorCode::PermissionDenied);
    // No OS bind happened: the socket is still unbound.
    CHECK(codeOf((*tcp)->localEndpoint()) == NetErrorCode::BadHandle);

    auto udp = factory->openUdp(AddressFamily::Ipv4);
    REQUIRE(udp.has_value());
    CHECK(codeOf((*udp)->bind(endpointOf(v4(127, 0, 0, 1, 0)))) == NetErrorCode::PermissionDenied);
    CHECK_FALSE((*udp)->localEndpoint().has_value());

    auto const allowed =
        makePolicedSocketFactory(native.loop, policyOf({ { NetworkOperation::Bind, "127.0.0.1:*" } }));
    auto bound = allowed->openTcp(AddressFamily::Ipv4);
    REQUIRE(bound.has_value());
    CHECK((*bound)->bind(endpointOf(v4(127, 0, 0, 1, 0))).has_value());
    CHECK((*bound)->localEndpoint().has_value());
    auto wildcard = allowed->openTcp(AddressFamily::Ipv4);
    REQUIRE(wildcard.has_value());
    CHECK(codeOf((*wildcard)->bind(endpointOf(v4(0, 0, 0, 0, 0)))) == NetErrorCode::PermissionDenied);
}

TEST_CASE("Policed.connectAndSendChecked")
{
    auto native = NativeLoop {};
    auto const factory = makePolicedSocketFactory(native.loop, NetworkPolicy::denyAll());
    auto const remote = endpointOf(v4(127, 0, 0, 1, 9));

    auto tcp = factory->openTcp(AddressFamily::Ipv4);
    REQUIRE(tcp.has_value());
    auto const connected = native.loop.blockOn((*tcp)->connect(remote));
    CHECK(codeOf(connected) == NetErrorCode::PermissionDenied);

    auto udp = factory->openUdp(AddressFamily::Ipv4);
    REQUIRE(udp.has_value());
    CHECK(codeOf((*udp)->connect(remote)) == NetErrorCode::PermissionDenied);
    auto const sent = native.loop.blockOn((*udp)->send(std::vector<std::byte>(4), remote));
    CHECK(codeOf(sent) == NetErrorCode::PermissionDenied);
    // Nothing was sent, so nothing bound the socket implicitly.
    CHECK_FALSE((*udp)->localEndpoint().has_value());
}

TEST_CASE("Policed.unboundListenChecksBindThenListen")
{
    auto native = NativeLoop {};
    auto const loopback = v4(127, 0, 0, 1, 0);

    SECTION("a listen rule alone refuses an unbound listen")
    {
        auto const factory =
            makePolicedSocketFactory(native.loop, policyOf({ { NetworkOperation::Listen, "*:*" } }));
        auto tcp = factory->openTcp(AddressFamily::Ipv4);
        REQUIRE(tcp.has_value());
        CHECK(codeOf((*tcp)->listen(16)) == NetErrorCode::PermissionDenied);
        CHECK(codeOf((*tcp)->localEndpoint()) == NetErrorCode::BadHandle);
    }
    SECTION("the implicit bind is a bind of the wildcard at port 0, then a listen of the bound address")
    {
        auto const factory = makePolicedSocketFactory(
            native.loop,
            policyOf({ { NetworkOperation::Bind, "0.0.0.0:0" }, { NetworkOperation::Listen, "0.0.0.0:*" } }));
        auto tcp = factory->openTcp(AddressFamily::Ipv4);
        REQUIRE(tcp.has_value());
        CHECK((*tcp)->listen(16).has_value());
    }
    SECTION("the listen is checked on the address bound, not on the one allowed")
    {
        auto const factory = makePolicedSocketFactory(
            native.loop,
            policyOf({ { NetworkOperation::Bind, "*:*" }, { NetworkOperation::Listen, "127.0.0.1:8080" } }));
        auto tcp = factory->openTcp(AddressFamily::Ipv4);
        REQUIRE(tcp.has_value());
        CHECK(codeOf((*tcp)->listen(16)) == NetErrorCode::PermissionDenied);
    }
    SECTION("an explicitly bound socket is checked as a listen of its address")
    {
        auto const factory =
            makePolicedSocketFactory(native.loop,
                                     policyOf({ { NetworkOperation::Bind, "127.0.0.1:*" },
                                                { NetworkOperation::Listen, "127.0.0.1:*" } }));
        auto tcp = factory->openTcp(AddressFamily::Ipv4);
        REQUIRE(tcp.has_value());
        REQUIRE((*tcp)->bind(endpointOf(loopback)).has_value());
        CHECK((*tcp)->listen(16).has_value());
    }
}

TEST_CASE("Policed.resolverDropsMapped")
{
    auto const mapped =
        IpSocketAddress { .address = Ipv6Address { .segments = { 0, 0, 0, 0, 0, 0xffff, 0x0102, 0x0304 } },
                          .port = 80 };
    auto inner = FixedResolver { { endpointOf(mapped), endpointOf(v4(1, 2, 3, 4, 80)) } };
    auto gate = LookupGate { 2 };
    auto const any = parseLookupRule("*");
    REQUIRE(any.has_value());
    auto const resolver = makePolicedResolver(inner, NetworkPolicy { {}, { *any } }, gate);

    auto const answer = core::async::syncRun(resolver->resolve("example.com", 80, nullptr));
    REQUIRE(answer.has_value());
    REQUIRE(answer->size() == 1);
    auto const address = core::net::toIpSocketAddress(answer->front());
    REQUIRE(address.has_value());
    CHECK(*address == v4(1, 2, 3, 4, 80));

    // Only mapped answers: nothing is left, which is a name without addresses.
    auto onlyMapped = FixedResolver { { endpointOf(mapped) } };
    auto const empty =
        core::async::syncRun(makePolicedResolver(onlyMapped, NetworkPolicy { {}, { *any } }, gate)
                                 ->resolve("example.com", 80, nullptr));
    CHECK(codeOf(empty) == NetErrorCode::NameNotFound);
}

TEST_CASE("Policed.resolverRefusesDeniedNames")
{
    auto inner = FixedResolver { { endpointOf(v4(1, 2, 3, 4, 80)) } };
    auto gate = LookupGate { 2 };
    auto const rule = parseLookupRule("*.example.com");
    REQUIRE(rule.has_value());
    auto const resolver = makePolicedResolver(inner, NetworkPolicy { {}, { *rule } }, gate);

    auto const denied = core::async::syncRun(resolver->resolve("example.org", 80, nullptr));
    CHECK(codeOf(denied) == NetErrorCode::PermissionDenied);
    CHECK(inner.hosts().empty());

    auto const allowed = core::async::syncRun(resolver->resolve("www.Example.com", 80, nullptr));
    CHECK(allowed.has_value());
    CHECK(inner.hosts() == std::vector<std::string> { "www.Example.com" });

    // A literal is no lookup: no lookup rule governs it, and the addresses are checked where they are used.
    auto const literal = core::async::syncRun(resolver->resolve("192.0.2.1", 80, nullptr));
    CHECK(literal.has_value());
}

TEST_CASE("Policed.lookupsCappedProcessWide", "[threading]")
{
    auto native = NativeLoop {};
    // Three threads: two lookups may hold two of them; the third is left for file I/O.
    auto blocking = core::async::ThreadPoolExecutor { 3 };
    auto const held = std::make_shared<HeldResolver>();
    auto system = core::net::ExecutorAddressResolver { blocking, held, { .maxInFlight = 8 } };
    auto gate = LookupGate { 2 };
    // Two contexts' resolvers, one gate: the cap is the process's, not each resolver's.
    auto const first = makePolicedResolver(system, NetworkPolicy::allowAll(), gate);
    auto const second = makePolicedResolver(system, NetworkPolicy::allowAll(), gate);

    auto answered = std::size_t { 0 };
    auto enteredWhileHeld = std::size_t { 0 };
    auto waitingWhileHeld = std::size_t { 0 };
    auto jobRanWhileHeld = false;
    auto jobRan = std::atomic<bool> { false };
    auto lookup = [](core::net::IAsyncAddressResolver* resolver,
                     core::net::EventLoop* loop,
                     std::size_t* done) -> core::async::Task<void> {
        auto const result = co_await resolver->resolve("name.example", 80, loop);
        if (result.has_value())
            ++*done;
    };
    // A file read meanwhile: a job on the blocking pool, once the lookups hold what they may.
    auto readFile = [](core::net::EventLoop* loop,
                       core::async::IExecutor* pool,
                       HeldResolver* resolver,
                       std::atomic<bool>* ran) -> core::async::Task<void> {
        std::ignore = co_await core::net::testing::waitUntil(
            loop, [resolver] { return resolver->entered() >= 2; }, 5'000);
        co_await core::async::ResumeOn { *pool };
        ran->store(true);
        co_await core::async::ResumeOn { *loop };
    };
    auto observe = [](core::net::EventLoop* loop,
                      HeldResolver* resolver,
                      LookupGate* lookups,
                      std::atomic<bool> const* ran,
                      std::size_t* entered,
                      std::size_t* waiting,
                      bool* ranWhileHeld) -> core::async::Task<void> {
        std::ignore = co_await core::net::testing::waitUntil(
            loop, [resolver] { return resolver->entered() >= 2; }, 5'000);
        // Long enough for a third lookup to reach the inner resolver, were it let through.
        co_await loop->delay(50ms);
        *entered = resolver->entered();
        *waiting = lookups->waiting();
        *ranWhileHeld = co_await core::net::testing::waitUntil(loop, [ran] { return ran->load(); }, 2'000);
        // Released whatever was seen, so that a failure ends rather than hangs.
        resolver->release();
    };

    auto tasks = std::vector<core::async::Task<void>> {};
    for (auto const index: std::views::iota(0, 5))
        tasks.push_back(lookup(index % 2 == 0 ? first.get() : second.get(), &native.loop, &answered));
    tasks.push_back(readFile(&native.loop, &blocking, held.get(), &jobRan));
    tasks.push_back(observe(
        &native.loop, held.get(), &gate, &jobRan, &enteredWhileHeld, &waitingWhileHeld, &jobRanWhileHeld));
    auto all = [](std::vector<core::async::Task<void>> children) -> core::async::Task<void> {
        co_await core::async::whenAll(std::move(children));
    };
    auto const finished = core::net::testing::blockOnWithin(native.loop, all(std::move(tasks)), 10s);
    if (!finished)
        held->release();

    REQUIRE(finished);
    CHECK(enteredWhileHeld == 2);
    CHECK(waitingWhileHeld == 3);
    CHECK(jobRanWhileHeld);
    CHECK(answered == 5);
    CHECK(held->mostAtOnce() == 2);
    CHECK(gate.inFlight() == 0);
}

TEST_CASE("Policed.lookupGateHandsOnAndForgets")
{
    // One slot: a waiter whose flow is stopped while queued leaves the queue; a queued waiter is handed the
    // slot its holder lets go of, which is never given back in between.
    auto native = NativeLoop {};
    auto gate = LookupGate { 1 };
    struct Seen
    {
        std::size_t waitingAfterStop = 1;
        uint32_t inFlightAfterStop = 0;
        bool handedOn = false;
        std::size_t waitingAtRelease = 0;
        uint32_t inFlightWhileHandedOn = 0;
    };
    auto seen = Seen {};
    auto scenario = [](core::net::EventLoop* loop, LookupGate* gate, Seen* seen) -> core::async::Task<void> {
        auto held = std::optional<LookupSlot> { co_await gate->enter(loop) };
        auto wait = [](LookupGate* gate, core::net::EventLoop* loop) -> core::async::Task<void> {
            std::ignore = co_await gate->enter(loop);
        };
        auto pause = [](core::net::EventLoop* loop) -> core::async::Task<void> {
            co_await loop->delay(10ms);
        };
        std::ignore = co_await core::async::whenAny(wait(gate, loop), pause(loop));
        seen->waitingAfterStop = gate->waiting();
        seen->inFlightAfterStop = gate->inFlight();
        auto take = [](LookupGate* gate, core::net::EventLoop* loop, Seen* seen) -> core::async::Task<void> {
            auto const slot = co_await gate->enter(loop);
            seen->handedOn = true;
            seen->inFlightWhileHandedOn = gate->inFlight();
        };
        auto release = [](std::optional<LookupSlot>* held,
                          LookupGate* gate,
                          core::net::EventLoop* loop,
                          Seen* seen) -> core::async::Task<void> {
            // Once the taker queued, whichever of the two whenAll() started first.
            for ([[maybe_unused]] auto const turn: std::views::iota(0, 1000))
            {
                if (gate->waiting() != 0)
                    break;
                co_await loop->delay(1ms);
            }
            seen->waitingAtRelease = gate->waiting();
            held->reset();
        };
        co_await core::async::whenAll(take(gate, loop, seen), release(&held, gate, loop, seen));
    };
    REQUIRE(core::net::testing::blockOnWithin(native.loop, scenario(&native.loop, &gate, &seen), 5s));
    CHECK(seen.waitingAfterStop == 0);
    CHECK(seen.inFlightAfterStop == 1);
    CHECK(seen.waitingAtRelease == 1);
    CHECK(seen.handedOn);
    CHECK(seen.inFlightWhileHandedOn == 1);
    CHECK(gate.inFlight() == 0);
}
