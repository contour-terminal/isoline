// SPDX-License-Identifier: Apache-2.0
#pragma once
// The sockets' test world (P14b Tasks 7–9): a real loop (loopback only, every wait bounded), the policed
// socket factory under a spy that counts what reaches it, the WASI fixture over both, and a guest of
// SocketsGuest.

#include <core/async/ResumeOn.hpp>
#include <core/async/Task.hpp>
#include <core/net/IAsyncDatagramSocket.hpp>
#include <core/net/IListener.hpp>
#include <core/net/ISocket.hpp>
#include <core/net/ITcpSocket.hpp>
#include <core/net/IpSocketAddress.hpp>
#include <core/net/PlatformLoop.hpp>
#include <core/net/SocketAddress.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/api/Bindings.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/generated/sockets/types.hpp>
#include <isoline/wasi/policy/NetworkPolicy.hpp>
#include <isoline/wasi/policy/PolicedSocketFactory.hpp>
#include <isoline/wasi/sockets/HostTcpSocket.hpp>
#include <isoline/wasi/testing/SocketsGuest.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

namespace isoline::wasi::testing
{

namespace socketTypes = isoline::wasi::generated::sockets::types;

/// The WIT IPv4 socket address @p a.@p b.@p c.@p d:@p port.
[[nodiscard]] inline socketTypes::IpSocketAddress witV4(
    uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port)
{
    return isoline::component::api::typed::Case<"ipv4", socketTypes::Ipv4SocketAddress> {
        socketTypes::Ipv4SocketAddress { .port = port, .address = { a, b, c, d } }
    };
}

/// The WIT IPv6 socket address of @p segments, port @p port.
[[nodiscard]] inline socketTypes::IpSocketAddress witV6(std::array<uint16_t, 8> const& segments,
                                                        uint16_t port)
{
    auto const& s = segments;
    return isoline::component::api::typed::Case<"ipv6", socketTypes::Ipv6SocketAddress> {
        socketTypes::Ipv6SocketAddress { .port = port,
                                         .flowInfo = 0,
                                         .address = { s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7] },
                                         .scopeId = 0 }
    };
}

/// The port of @p address.
[[nodiscard]] inline uint16_t portOf(socketTypes::IpSocketAddress const& address)
{
    return std::visit([](auto const& alternative) { return alternative.value.port; }, address);
}

/// The label of the error-code @p error.
[[nodiscard]] inline std::string_view labelOf(socketTypes::ErrorCode const& error)
{
    return std::visit([](auto const& alternative) { return std::decay_t<decltype(alternative)>::Label; },
                      error);
}

/// The error case @p answer failed with (REQUIREd to have failed).
template <typename T>
[[nodiscard]] std::string_view caseOf(std::expected<T, socketTypes::ErrorCode> const& answer)
{
    REQUIRE_FALSE(answer.has_value());
    return labelOf(answer.error());
}

/// What a spy saw reach the sockets below it.
struct SocketSpyCounts
{
    std::size_t binds = 0;              ///< Binds asked for.
    std::size_t connects = 0;           ///< Connects asked for.
    std::size_t listens = 0;            ///< Listens asked for.
    std::optional<uint32_t> backlog {}; ///< The backlog of the last listen.
    std::size_t accepts = 0;            ///< Accepts asked of the listeners.
};

/// A listener that counts the accepts asked of it, then asks its inner listener.
class SpyListener final: public core::net::IListener
{
  public:
    SpyListener(std::unique_ptr<core::net::IListener> inner, std::shared_ptr<SocketSpyCounts> counts) noexcept
        :
        _inner { std::move(inner) }, _counts { std::move(counts) }
    {
    }

    [[nodiscard]] core::async::Task<core::net::AcceptResult> accept() override
    {
        ++_counts->accepts;
        return _inner->accept();
    }

    [[nodiscard]] uint16_t boundPort() const noexcept override { return _inner->boundPort(); }

    [[nodiscard]] core::platform::NativeHandle nativeHandle() const noexcept override
    {
        return _inner->nativeHandle();
    }

    [[nodiscard]] std::expected<core::net::ResolvedEndpoint, core::net::NetError> localEndpoint()
        const override
    {
        return _inner->localEndpoint();
    }

    [[nodiscard]] std::expected<uint64_t, core::net::NetError> option(
        core::net::SocketOption option) const override
    {
        return _inner->option(option);
    }

    [[nodiscard]] std::expected<void, core::net::NetError> setOption(core::net::SocketOption option,
                                                                     uint64_t value) override
    {
        return _inner->setOption(option, value);
    }

  protected:
    void doClose() noexcept override { _inner->close(); }

  private:
    std::unique_ptr<core::net::IListener> _inner;
    std::shared_ptr<SocketSpyCounts> _counts;
};

/// A TCP socket that counts what is asked of it, then asks its inner socket.
class SpyTcpSocket final: public core::net::ITcpSocket
{
  public:
    SpyTcpSocket(std::shared_ptr<core::net::ITcpSocket> inner,
                 std::shared_ptr<SocketSpyCounts> counts) noexcept:
        _inner { std::move(inner) }, _counts { std::move(counts) }
    {
    }

    [[nodiscard]] std::expected<void, core::net::NetError> bind(
        core::net::ResolvedEndpoint const& local) override
    {
        ++_counts->binds;
        return _inner->bind(local);
    }

    [[nodiscard]] core::async::Task<core::net::SocketResult> connect(
        core::net::ResolvedEndpoint remote) override
    {
        ++_counts->connects;
        return _inner->connect(remote);
    }

    [[nodiscard]] std::expected<std::unique_ptr<core::net::IListener>, core::net::NetError> listen(
        uint32_t backlog) override
    {
        ++_counts->listens;
        _counts->backlog = backlog;
        return _inner->listen(backlog).transform([this](std::unique_ptr<core::net::IListener> listener) {
            return std::unique_ptr<core::net::IListener> { std::make_unique<SpyListener>(std::move(listener),
                                                                                         _counts) };
        });
    }

    [[nodiscard]] std::expected<core::net::ResolvedEndpoint, core::net::NetError> localEndpoint()
        const override
    {
        return _inner->localEndpoint();
    }

    [[nodiscard]] std::expected<uint64_t, core::net::NetError> option(
        core::net::SocketOption option) const override
    {
        return _inner->option(option);
    }

    [[nodiscard]] std::expected<void, core::net::NetError> setOption(core::net::SocketOption option,
                                                                     uint64_t value) override
    {
        return _inner->setOption(option, value);
    }

  private:
    std::shared_ptr<core::net::ITcpSocket> _inner;
    std::shared_ptr<SocketSpyCounts> _counts;
};

/// What a spy saw of the datagram sockets below it.
struct DatagramSpyCounts
{
    std::size_t sendsInFlight = 0;     ///< Sends started and not yet ended.
    std::size_t mostSendsInFlight = 0; ///< The most at once.
};

/// A datagram socket that counts its sends in flight, then asks its inner socket.
class SpyDatagramSocket final: public core::net::IAsyncDatagramSocket
{
  public:
    SpyDatagramSocket(std::shared_ptr<core::net::IAsyncDatagramSocket> inner,
                      std::shared_ptr<DatagramSpyCounts> counts,
                      core::net::EventLoop& loop) noexcept:
        _inner { std::move(inner) }, _counts { std::move(counts) }, _loop { &loop }
    {
    }

    [[nodiscard]] std::expected<void, core::net::NetError> bind(
        core::net::ResolvedEndpoint const& local) override
    {
        return _inner->bind(local);
    }

    [[nodiscard]] std::expected<void, core::net::NetError> connect(
        std::optional<core::net::ResolvedEndpoint> remote) override
    {
        return _inner->connect(remote);
    }

    [[nodiscard]] core::async::Task<std::expected<core::net::AsyncDatagram, core::net::NetError>> receive(
        std::size_t maxBytes) override
    {
        return _inner->receive(maxBytes);
    }

    [[nodiscard]] core::async::Task<std::expected<void, core::net::NetError>> send(
        std::vector<std::byte> payload, std::optional<core::net::ResolvedEndpoint> to) override
    {
        return counted(_inner, _counts, _loop, std::move(payload), to);
    }

    [[nodiscard]] std::expected<core::net::ResolvedEndpoint, core::net::NetError> localEndpoint()
        const override
    {
        return _inner->localEndpoint();
    }

    [[nodiscard]] std::expected<core::net::ResolvedEndpoint, core::net::NetError> remoteEndpoint()
        const override
    {
        return _inner->remoteEndpoint();
    }

    [[nodiscard]] std::expected<uint64_t, core::net::NetError> option(
        core::net::SocketOption option) const override
    {
        return _inner->option(option);
    }

    [[nodiscard]] std::expected<void, core::net::NetError> setOption(core::net::SocketOption option,
                                                                     uint64_t value) override
    {
        return _inner->setOption(option, value);
    }

    void close() noexcept override { _inner->close(); }

  private:
    /// The send of @p inner, counted in flight while it runs, which is at least one turn of @p loop: a send
    /// on the loopback completes at once otherwise, and two would never overlap.
    [[nodiscard]] static core::async::Task<std::expected<void, core::net::NetError>> counted(
        std::shared_ptr<core::net::IAsyncDatagramSocket> inner,
        std::shared_ptr<DatagramSpyCounts> counts,
        core::net::EventLoop* loop,
        std::vector<std::byte> payload,
        std::optional<core::net::ResolvedEndpoint> to)
    {
        ++counts->sendsInFlight;
        counts->mostSendsInFlight = std::max(counts->mostSendsInFlight, counts->sendsInFlight);
        co_await core::async::ResumeOn { *loop };
        auto result = co_await inner->send(std::move(payload), to);
        --counts->sendsInFlight;
        co_return result;
    }

    std::shared_ptr<core::net::IAsyncDatagramSocket> _inner;
    std::shared_ptr<DatagramSpyCounts> _counts;
    core::net::EventLoop* _loop;
};

/// A socket factory over another, whose TCP sockets count what is asked of them.
class SpySocketFactory final: public policy::ISocketFactory
{
  public:
    /// @param inner The factory it asks.
    /// @param loop Where its datagram sockets' sends take a turn.
    SpySocketFactory(policy::ISocketFactory& inner, core::net::EventLoop& loop) noexcept:
        _inner { &inner }, _loop { &loop }
    {
    }

    [[nodiscard]] std::expected<std::shared_ptr<core::net::ITcpSocket>, core::net::NetError> openTcp(
        core::net::AddressFamily family) override
    {
        ++opened;
        return _inner->openTcp(family).transform([this](std::shared_ptr<core::net::ITcpSocket> socket) {
            return std::shared_ptr<core::net::ITcpSocket> { std::make_shared<SpyTcpSocket>(std::move(socket),
                                                                                           counts) };
        });
    }

    [[nodiscard]] std::expected<std::shared_ptr<core::net::IAsyncDatagramSocket>, core::net::NetError>
    openUdp(core::net::AddressFamily family) override
    {
        ++opened;
        return _inner->openUdp(family).transform(
            [this](std::shared_ptr<core::net::IAsyncDatagramSocket> socket) {
                return std::shared_ptr<core::net::IAsyncDatagramSocket> { std::make_shared<SpyDatagramSocket>(
                    std::move(socket), datagrams, *_loop) };
            });
    }

    std::shared_ptr<SocketSpyCounts> counts = std::make_shared<SocketSpyCounts>(); ///< What its sockets saw.
    std::shared_ptr<DatagramSpyCounts> datagrams =
        std::make_shared<DatagramSpyCounts>(); ///< What its datagram sockets saw.
    std::size_t opened = 0;                    ///< Sockets opened.

  private:
    policy::ISocketFactory* _inner;
    core::net::EventLoop* _loop;
};

/// The policy of @p rules, each an operation and its rule's text; each must parse.
[[nodiscard]] inline policy::NetworkPolicy policyOf(
    std::vector<std::pair<policy::NetworkOperation, std::string_view>> const& rules)
{
    auto parsed = std::vector<policy::NetworkRule> {};
    for (auto const& [operation, text]: rules)
    {
        auto rule = policy::parseNetworkRule(operation, text);
        REQUIRE(rule.has_value());
        parsed.push_back(*rule);
    }
    return policy::NetworkPolicy { std::move(parsed), {} };
}

/// A policy that admits every bind, connect and listen on the loopback addresses.
[[nodiscard]] inline policy::NetworkPolicy loopbackPolicy()
{
    using policy::NetworkOperation;
    return policyOf({ { NetworkOperation::Bind, "127.0.0.1:*" },
                      { NetworkOperation::Bind, "[::1]:*" },
                      { NetworkOperation::Connect, "127.0.0.1:*" },
                      { NetworkOperation::Connect, "[::1]:*" },
                      { NetworkOperation::Listen, "127.0.0.1:*" },
                      { NetworkOperation::Listen, "[::1]:*" } });
}

/// The sum of the bytes of a SocketsGuest pattern of @p total bytes (byte i is i mod 251), modulo 2^32.
[[nodiscard]] inline uint32_t patternSum(std::size_t total)
{
    auto sum = uint32_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, total))
        sum += static_cast<uint32_t>(index % 251);
    return sum;
}

/// What a peer read.
struct PeerRead
{
    std::size_t bytes = 0; ///< How many.
    uint32_t sum = 0;      ///< Their sum.
    bool ended = false;    ///< Whether it saw the end (the guest's half-close).
};

/// A peer's connection: reads @p socket until its end into @p read; then writes @p reply bytes of the
/// SocketsGuest pattern and closes.
[[nodiscard]] inline core::async::Task<void> readAllThenReply(std::shared_ptr<core::net::ISocket> socket,
                                                              std::shared_ptr<PeerRead> read,
                                                              std::size_t reply)
{
    auto buffer = std::vector<std::byte>(std::size_t { 64 } * 1024);
    while (true)
    {
        auto const count = co_await socket->read(buffer);
        if (!count || *count == 0)
        {
            read->ended = count.has_value();
            break;
        }
        for (auto const byte: std::span { buffer }.first(*count))
            read->sum += static_cast<uint32_t>(byte);
        read->bytes += *count;
    }
    auto bytes = std::vector<std::byte>(reply);
    for (auto const index: std::views::iota(std::size_t { 0 }, reply))
        bytes[index] = static_cast<std::byte>(index % 251);
    if (!bytes.empty())
        std::ignore = co_await socket->write(bytes);
    socket->close();
}

/// A core-cpp listener on 127.0.0.1, the peer of the guest's connections.
class LoopbackServer
{
  public:
    /// @param loop The loop it accepts on.
    /// @param backlog Its listen backlog.
    explicit LoopbackServer(core::net::EventLoop& loop, uint32_t backlog = 4): _loop { &loop }
    {
        auto socket = core::net::openTcpSocket(loop, core::net::AddressFamily::Ipv4);
        REQUIRE(socket.has_value());
        REQUIRE((*socket)
                    ->bind(core::net::toEndpoint(core::net::IpSocketAddress {
                        .address = core::net::Ipv4Address { .octets = { 127, 0, 0, 1 } } }))
                    .has_value());
        auto listening = (*socket)->listen(backlog);
        REQUIRE(listening.has_value());
        _listener = std::move(*listening);
        port = _listener->boundPort();
    }

    /// Accepts the next connection, driving the loop.
    /// @return The connection.
    [[nodiscard]] std::shared_ptr<core::net::ISocket> accept()
    {
        auto accepted = _loop->blockOn(_listener->accept());
        REQUIRE(accepted.has_value());
        return std::shared_ptr<core::net::ISocket> { std::move(*accepted) };
    }

    uint16_t port = 0; ///< Its port.

  private:
    core::net::EventLoop* _loop;
    std::unique_ptr<core::net::IListener> _listener;
};

/// How long a test waits for the loopback at most.
inline constexpr auto LoopbackDeadline = std::chrono::seconds { 10 };

/// A sockets world: a real loop, the policed factory under a spy, the fixture and a guest.
class SocketWorld
{
  public:
    /// @param network The policy the factory checks.
    /// @param limits The WASI limits.
    explicit SocketWorld(policy::NetworkPolicy network = loopbackPolicy(), WasiLimits limits = {}):
        _policed { policy::makePolicedSocketFactory(loop, std::move(network)) },
        spy { *_policed, loop },
        _limits { limits }
    {
        fixture.useLoop(loop);
        fixture.useSockets(spy);
        _rig.emplace(fixture, SocketsGuest, Grants {}, limits);
        _context.emplace(_rig->store());
        environment = sockets::socketEnvironment(fixture.services(), limits, _rig->host().resourceTypes());
    }

    SocketWorld(SocketWorld const&) = delete;
    SocketWorld& operator=(SocketWorld const&) = delete;
    SocketWorld(SocketWorld&&) = delete;
    SocketWorld& operator=(SocketWorld&&) = delete;

    /// Ends the guest before the loop its sockets are registered with.
    ~SocketWorld()
    {
        _context.reset();
        _rig.reset();
    }

    /// A call of the store's context.
    [[nodiscard]] isoline::component::api::typed::HostCall call() noexcept
    {
        return isoline::component::api::typed::HostCall { *_context };
    }

    /// The guest.
    [[nodiscard]] GuestRig& rig() noexcept { return *_rig; }

    /// A new unbound TCP socket of @p family, held by the test.
    [[nodiscard]] std::unique_ptr<sockets::HostTcpSocket> tcp(
        core::net::AddressFamily family = core::net::AddressFamily::Ipv4)
    {
        auto socket = spy.openTcp(family);
        REQUIRE(socket.has_value());
        return std::make_unique<sockets::HostTcpSocket>(family, std::move(*socket), environment, nullptr);
    }

    /// Hands the guest a new unbound TCP socket of @p family in @p slot.
    /// @return The socket, which the store owns.
    sockets::HostTcpSocket& give(uint32_t slot,
                                 core::net::AddressFamily family = core::net::AddressFamily::Ipv4)
    {
        auto socket = tcp(family);
        auto* const object = socket.get();
        auto own =
            _rig->store().newObject(_rig->host().resourceTypes().socketsTypesTcpSocket, std::move(socket));
        REQUIRE(own.has_value());
        auto const value = *own;
        REQUIRE(_rig->callWith("hold",
                               [slot, value](auto& builder) {
                                   builder.scalar(slot);
                                   builder.resource(value);
                               })
                    .end
                == CallEnd::Returned);
        return *object;
    }

    /// Connects @p socket to @p remote, driving the loop to the end.
    [[nodiscard]] std::expected<isoline::component::api::typed::Unit, socketTypes::ErrorCode> connect(
        sockets::HostTcpSocket& socket, socketTypes::IpSocketAddress remote)
    {
        auto result = loop.blockOn(socket.connect(call(), std::move(remote)));
        REQUIRE(result.has_value());
        return std::move(*result);
    }

    /// Calls the guest's @p name with @p args and waits for it to return, turning the real loop (bounded).
    [[nodiscard]] uint32_t await(std::string_view name, std::vector<uint32_t> const& args = {})
    {
        auto driven = _rig->call(name, args);
        auto const deadline = std::chrono::steady_clock::now() + LoopbackDeadline;
        while (driven.end == CallEnd::Blocked && std::chrono::steady_clock::now() < deadline)
        {
            std::ignore = loop.runOnce(std::chrono::milliseconds { 5 });
            driven = _rig->resume();
        }
        REQUIRE(driven.end == CallEnd::Returned);
        REQUIRE(driven.value.has_value());
        return *driven.value;
    }

    /// Turns the loop for @p duration.
    void turnFor(std::chrono::milliseconds duration)
    {
        auto const until = std::chrono::steady_clock::now() + duration;
        while (std::chrono::steady_clock::now() < until)
            std::ignore = loop.runOnce(std::chrono::milliseconds { 5 });
    }

    /// Turns the loop until @p done holds, or for LoopbackDeadline at most: what a test waits with for
    /// something to happen, which it checks afterwards (turnFor() is for what must not happen).
    /// @param done Whether it happened; asked before each turn.
    template <std::predicate Done>
    void turnUntil(Done const& done)
    {
        auto const deadline = std::chrono::steady_clock::now() + LoopbackDeadline;
        while (!done() && std::chrono::steady_clock::now() < deadline)
            std::ignore = loop.runOnce(std::chrono::milliseconds { 5 });
    }

    core::net::PlatformLoop loop {}; ///< The real loop.

  private:
    std::unique_ptr<policy::ISocketFactory> _policed;

  public:
    SpySocketFactory spy;                      ///< Over the policed factory.
    WasiFixture fixture {};                    ///< Over the loop and the spy.
    sockets::SocketEnvironment environment {}; ///< The sockets' environment over the fixture's services.

  private:
    WasiLimits _limits;
    std::optional<GuestRig> _rig {};
    std::optional<isoline::component::api::HostComponentContext> _context {};
};

} // namespace isoline::wasi::testing
