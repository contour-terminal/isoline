// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:sockets' TCP socket (P14b D4, Tasks 7–8): one WIT resource over a state machine (TcpStates.hpp), the
// core-cpp object below it held by shared_ptr — the unconnected ITcpSocket, the connection's ISocket or the
// listener — so that the streams it hands out keep working after the guest dropped the handle, and the OS
// socket closes only after its last share (WIT). Every bind, connect and listen goes through the WasiHost's
// policed socket factory (D3); the arguments are checked first (Addresses.hpp).

#include <core/net/IListener.hpp>
#include <core/net/ISocket.hpp>
#include <core/net/ITcpSocket.hpp>
#include <core/net/IpSocketAddress.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <tuple>

#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/WasiServices.hpp>
#include <isoline/wasi/generated/ResourceTypes.hpp>
#include <isoline/wasi/generated/sockets/types.hpp>
#include <isoline/wasi/sockets/ContextQuota.hpp>
#include <isoline/wasi/sockets/TcpStates.hpp>

namespace isoline::wasi::sockets
{

/// The listen backlog a socket listens with unless the guest set one (wasmtime's).
inline constexpr uint32_t DefaultListenBacklog = 128;

/// What every socket of one WasiHost is built over.
struct SocketEnvironment
{
    core::net::EventLoop* loop = nullptr;            ///< Where the accept stream and the pumps run.
    policy::ISocketFactory* factory = nullptr;       ///< The policed socket factory (D3).
    generated::ResourceTypes const* types = nullptr; ///< The resource types accepted sockets are adopted as.
    WasiLimits limits {};                            ///< maxSockets, maxListenBacklog, maxReadChunk, …
    std::shared_ptr<ContextQuota> sockets;           ///< Each context's TCP and UDP sockets open.
};

/// The environment of @p services' sockets.
/// @param services The loop and the socket factory; outlive every socket.
/// @param limits The WASI limits.
/// @param types The resource types; outlive every socket.
/// @return It, with a quota of its own.
[[nodiscard]] SocketEnvironment socketEnvironment(WasiServices const& services,
                                                  WasiLimits const& limits,
                                                  generated::ResourceTypes const& types);

/// A listener and its share-holders' end: the last share closes it, which ends its accept stream's pending
/// accept (Cancelled). Held by the socket and by its accept stream; the accept coroutine holds the listener
/// itself, for its accept only.
class ListenerShare
{
  public:
    /// @param listener The listener.
    explicit ListenerShare(std::shared_ptr<core::net::IListener> listener) noexcept:
        _listener { std::move(listener) }
    {
    }
    ListenerShare(ListenerShare const&) = delete;
    ListenerShare& operator=(ListenerShare const&) = delete;
    ListenerShare(ListenerShare&&) = delete;
    ListenerShare& operator=(ListenerShare&&) = delete;
    ~ListenerShare() { _listener->close(); }

    /// The listener.
    [[nodiscard]] std::shared_ptr<core::net::IListener> const& listener() const noexcept { return _listener; }

  private:
    std::shared_ptr<core::net::IListener> _listener;
};

/// Whether a socket's send or receive was called (each may be, once ever: WIT).
enum class StreamUse : uint8_t
{
    Unused, ///< Not yet.
    Used,   ///< Called; a second call is invalid-state.
};

/// What a TCP socket shares with its connect in flight and with the streams it handed out: its state, the
/// object below it, and its place in the socket quota. A stream holds the connection or the listener through
/// the core (an aliasing share), so the place is given back only with the last share of the OS object, not
/// when the guest drops the handle while a stream keeps the socket open.
struct TcpCore
{
    core::net::AddressFamily family = core::net::AddressFamily::Ipv4; ///< The family it was created with.
    TcpState state = TcpState::Unbound;                               ///< Where it is.
    std::shared_ptr<core::net::ITcpSocket> unconnected;               ///< Unbound, Bound, Connecting.
    std::shared_ptr<core::net::ISocket> connection;                   ///< Connected.
    std::shared_ptr<ListenerShare> listener;                          ///< Listening.
    uint32_t backlog = DefaultListenBacklog;                          ///< What listen will listen with.
    StreamUse send = StreamUse::Unused;                               ///< Whether send was called.
    StreamUse receive = StreamUse::Unused;                            ///< Whether receive was called.
    std::unique_ptr<QuotaPlace> place;                                ///< Its place in the socket quota.
};

/// A `tcp-socket` (D4).
class HostTcpSocket final: public generated::sockets::types::ITcpSocket
{
  public:
    /// An unbound socket the guest created.
    /// @param family The family it was created with.
    /// @param socket The policed socket.
    /// @param environment The WasiHost's socket environment.
    /// @param place Its place in its context's socket quota.
    HostTcpSocket(core::net::AddressFamily family,
                  std::shared_ptr<core::net::ITcpSocket> socket,
                  SocketEnvironment environment,
                  std::unique_ptr<QuotaPlace> place);

    /// A connection a listener accepted: Connected.
    /// @param family The listener's family.
    /// @param accepted The connection.
    /// @param environment The WasiHost's socket environment.
    /// @param place Its place in its context's socket quota.
    HostTcpSocket(core::net::AddressFamily family,
                  std::shared_ptr<core::net::ISocket> accepted,
                  SocketEnvironment environment,
                  std::unique_ptr<QuotaPlace> place);

    /// @return Where it is.
    [[nodiscard]] TcpState state() const noexcept { return _core->state; }

    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>> bind(
        typed::HostCall& call, generated::sockets::types::IpSocketAddress localAddress) noexcept override;
    [[nodiscard]] core::async::Task<
        typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>>>
    connect(typed::HostCall call, generated::sockets::types::IpSocketAddress remoteAddress) override;
    [[nodiscard]] typed::HostResult<
        std::expected<component::api::HostStream<typed::Own<generated::sockets::types::ITcpSocket>>,
                      generated::sockets::types::ErrorCode>>
    listen(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<
        component::api::HostFuture<std::expected<typed::Unit, generated::sockets::types::ErrorCode>>>
    send(typed::HostCall& call, component::api::typed::PassedStream<uint8_t> data) noexcept override;
    [[nodiscard]] typed::HostResult<std::tuple<
        component::api::HostStream<uint8_t>,
        component::api::HostFuture<std::expected<typed::Unit, generated::sockets::types::ErrorCode>>>>
    receive(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<
        std::expected<generated::sockets::types::IpSocketAddress, generated::sockets::types::ErrorCode>>
    getLocalAddress(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<
        std::expected<generated::sockets::types::IpSocketAddress, generated::sockets::types::ErrorCode>>
    getRemoteAddress(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<bool> getIsListening(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<generated::sockets::types::IpAddressFamily> getAddressFamily(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>>
    setListenBacklogSize(typed::HostCall& call, uint64_t value) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<bool, generated::sockets::types::ErrorCode>>
    getKeepAliveEnabled(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>>
    setKeepAliveEnabled(typed::HostCall& call, bool value) noexcept override;
    [[nodiscard]] typed::HostResult<
        std::expected<generated::sockets::types::Duration, generated::sockets::types::ErrorCode>>
    getKeepAliveIdleTime(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>>
    setKeepAliveIdleTime(typed::HostCall& call, generated::sockets::types::Duration value) noexcept override;
    [[nodiscard]] typed::HostResult<
        std::expected<generated::sockets::types::Duration, generated::sockets::types::ErrorCode>>
    getKeepAliveInterval(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>>
    setKeepAliveInterval(typed::HostCall& call, generated::sockets::types::Duration value) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<uint32_t, generated::sockets::types::ErrorCode>>
    getKeepAliveCount(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>>
    setKeepAliveCount(typed::HostCall& call, uint32_t value) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<uint8_t, generated::sockets::types::ErrorCode>> getHopLimit(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>>
    setHopLimit(typed::HostCall& call, uint8_t value) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<uint64_t, generated::sockets::types::ErrorCode>>
    getReceiveBufferSize(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>>
    setReceiveBufferSize(typed::HostCall& call, uint64_t value) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<uint64_t, generated::sockets::types::ErrorCode>>
    getSendBufferSize(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>>
    setSendBufferSize(typed::HostCall& call, uint64_t value) noexcept override;

  private:
    std::shared_ptr<TcpCore> _core;
    SocketEnvironment _environment;
};

/// wasi:sockets/types' static functions: tcp-socket.create and udp-socket.create, each counted against
/// WasiLimits::maxSockets per context (out-of-memory beyond it).
class HostSockets final: public generated::sockets::types::IHost
{
  public:
    /// @param environment The WasiHost's socket environment.
    explicit HostSockets(SocketEnvironment environment) noexcept: _environment { std::move(environment) } {}

    [[nodiscard]] typed::HostResult<std::expected<typed::Own<generated::sockets::types::ITcpSocket>,
                                                  generated::sockets::types::ErrorCode>>
    tcpSocketCreate(typed::HostCall& call,
                    generated::sockets::types::IpAddressFamily addressFamily) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Own<generated::sockets::types::IUdpSocket>,
                                                  generated::sockets::types::ErrorCode>>
    udpSocketCreate(typed::HostCall& call,
                    generated::sockets::types::IpAddressFamily addressFamily) noexcept override;

  private:
    SocketEnvironment _environment;
};

} // namespace isoline::wasi::sockets
