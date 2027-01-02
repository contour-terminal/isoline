// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:sockets' UDP socket (P14b D4, Task 9) over core-cpp's IAsyncDatagramSocket, which takes one receive
// and one send in flight: each direction is a DatagramLane, a first-in-first-out queue of at most
// WasiLimits::maxQueuedDatagramOperations operations (beyond: out-of-memory), the oldest one in flight. A
// cancelled operation leaves its lane. Every bind, connect and send to an explicit remote goes through the
// WasiHost's policed socket factory (D2: one Connect check per datagram, no per-destination state).

#include <core/async/AsyncQueue.hpp>
#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/IAsyncDatagramSocket.hpp>
#include <core/net/IpSocketAddress.hpp>

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <tuple>
#include <vector>

#include <isoline/wasi/generated/sockets/types.hpp>
#include <isoline/wasi/sockets/ContextQuota.hpp>
#include <isoline/wasi/sockets/HostTcpSocket.hpp>

namespace isoline::wasi::sockets
{

/// One direction of a UDP socket: its operations in arrival order, the oldest in flight.
class DatagramLane
{
  public:
    /// One operation's place in the lane.
    struct Waiter
    {
        /// @param loop The loop the operation waits on.
        explicit Waiter(core::net::EventLoop& loop):
            turn { loop, core::async::AsyncQueueOptions { .capacity = 1 } }
        {
        }

        /// Closed when the operation's turn comes, and never pushed to: it allocates nothing for an item.
        core::async::AsyncQueue<uint8_t> turn;
    };

    /// @param loop Where the operations wait.
    /// @param capacity The most operations it holds, the one in flight included.
    DatagramLane(core::net::EventLoop& loop, uint32_t capacity) noexcept:
        _loop { &loop }, _capacity { capacity }
    {
    }

    /// Takes a place at the end of the lane.
    /// @return The place; or null when the lane is full.
    [[nodiscard]] std::shared_ptr<Waiter> enter();

    /// Waits until @p waiter is the oldest in the lane.
    /// @throws core::async::OperationCancelled when the waiting flow is stopped.
    [[nodiscard]] core::async::Task<void> awaitTurn(std::shared_ptr<Waiter> waiter);

    /// Gives @p waiter's place up: done, or cancelled. The next one's turn comes when it was the oldest.
    void leave(Waiter const* waiter) noexcept;

    /// @return The operations in the lane.
    [[nodiscard]] std::size_t size() const;

  private:
    core::net::EventLoop* _loop;
    uint32_t _capacity;
    mutable std::mutex _mutex;
    std::vector<std::shared_ptr<Waiter>> _waiters; ///< The front one is in flight (or about to be).
};

/// What a UDP socket shares with its operations in flight.
struct UdpCore
{
    /// @param eventLoop Where the operations wait.
    /// @param capacity Each lane's capacity.
    UdpCore(core::net::AddressFamily addressFamily,
            std::shared_ptr<core::net::IAsyncDatagramSocket> datagramSocket,
            core::net::EventLoop& eventLoop,
            uint32_t capacity):
        family { addressFamily },
        socket { std::move(datagramSocket) },
        sends { eventLoop, capacity },
        receives { eventLoop, capacity }
    {
    }

    core::net::AddressFamily family;                         ///< The family it was created with.
    std::shared_ptr<core::net::IAsyncDatagramSocket> socket; ///< The policed socket.
    std::optional<core::net::IpSocketAddress> remote;        ///< The address it is connected to.
    DatagramLane sends;                                      ///< The sends, in order.
    DatagramLane receives;                                   ///< The receives, in order.
};

/// A `udp-socket` (D4).
class HostUdpSocket final: public generated::sockets::types::IUdpSocket
{
  public:
    /// @param family The family it was created with.
    /// @param socket The policed socket.
    /// @param environment The WasiHost's socket environment.
    /// @param place Its place in its context's socket quota.
    HostUdpSocket(core::net::AddressFamily family,
                  std::shared_ptr<core::net::IAsyncDatagramSocket> socket,
                  SocketEnvironment const& environment,
                  std::unique_ptr<QuotaPlace> place);
    HostUdpSocket(HostUdpSocket const&) = delete;
    HostUdpSocket& operator=(HostUdpSocket const&) = delete;
    HostUdpSocket(HostUdpSocket&&) = delete;
    HostUdpSocket& operator=(HostUdpSocket&&) = delete;

    /// Closes the socket: nothing else holds it (no stream outlives a UDP handle).
    ~HostUdpSocket() override;

    /// @return The operations queued or in flight: sends, receives.
    [[nodiscard]] std::tuple<std::size_t, std::size_t> queued() const;

    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>> bind(
        typed::HostCall& call, generated::sockets::types::IpSocketAddress localAddress) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>> connect(
        typed::HostCall& call, generated::sockets::types::IpSocketAddress remoteAddress) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>>
    disconnect(typed::HostCall& call) noexcept override;
    [[nodiscard]] core::async::Task<
        typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>>>
    send(typed::HostCall call,
         std::vector<uint8_t> data,
         std::optional<generated::sockets::types::IpSocketAddress> remoteAddress) override;
    [[nodiscard]] core::async::Task<typed::HostResult<
        std::expected<std::tuple<std::vector<uint8_t>, generated::sockets::types::IpSocketAddress>,
                      generated::sockets::types::ErrorCode>>>
    receive(typed::HostCall call) override;
    [[nodiscard]] typed::HostResult<
        std::expected<generated::sockets::types::IpSocketAddress, generated::sockets::types::ErrorCode>>
    getLocalAddress(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<
        std::expected<generated::sockets::types::IpSocketAddress, generated::sockets::types::ErrorCode>>
    getRemoteAddress(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<generated::sockets::types::IpAddressFamily> getAddressFamily(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<uint8_t, generated::sockets::types::ErrorCode>>
    getUnicastHopLimit(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>>
    setUnicastHopLimit(typed::HostCall& call, uint8_t value) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<uint64_t, generated::sockets::types::ErrorCode>>
    getReceiveBufferSize(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>>
    setReceiveBufferSize(typed::HostCall& call, uint64_t value) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<uint64_t, generated::sockets::types::ErrorCode>>
    getSendBufferSize(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, generated::sockets::types::ErrorCode>>
    setSendBufferSize(typed::HostCall& call, uint64_t value) noexcept override;

  private:
    std::shared_ptr<UdpCore> _core;
    /// Its place in the socket quota, given back with the handle: unlike TCP's, no stream outlives a UDP
    /// handle, and the destructor closes the OS socket, so an operation in flight holds the core alone.
    std::unique_ptr<QuotaPlace> _place;
};

} // namespace isoline::wasi::sockets
