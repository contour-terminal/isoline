// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/sockets/HostUdpSocket.hpp>

#include <core/net/SocketAddress.hpp>

#include <algorithm>
#include <cstddef>
#include <expected>
#include <utility>

#include <isoline/wasi/sockets/Addresses.hpp>
#include <isoline/wasi/sockets/ErrorMapping.hpp>
#include <isoline/wasi/sockets/SocketOptions.hpp>

namespace isoline::wasi::sockets
{

namespace
{
    namespace types = generated::sockets::types;
    using Unit = typed::Unit;
    using UnitAnswer = std::expected<Unit, types::ErrorCode>;
    using Datagram = std::tuple<std::vector<uint8_t>, types::IpSocketAddress>;
    using DatagramAnswer = std::expected<Datagram, types::ErrorCode>;

    /// The largest datagram a receive takes: the WIT's "theoretical maximum length of the data is 64 KiB".
    constexpr auto MaxDatagramBytes = std::size_t { 65'535 };

    /// The most bytes a datagram carries: what UDP's 16-bit length says, less its header. IPv4 carries 20
    /// fewer.
    constexpr auto MaxDatagramPayload = MaxDatagramBytes - 8;

    /// @return The error-code of @p error, without words.
    [[nodiscard]] types::ErrorCode codeOf(SocketError error)
    {
        return socketErrorCodeOf(error);
    }

    /// @return Ok, or the error-code of @p result's failure.
    [[nodiscard]] UnitAnswer unitOf(std::expected<void, types::ErrorCode> result)
    {
        if (!result)
            return std::unexpected { std::move(result.error()) };
        return Unit {};
    }

    /// An operation's place in its lane, given up when it ends, however it ends.
    class LaneTurn
    {
      public:
        LaneTurn(DatagramLane& lane, std::shared_ptr<DatagramLane::Waiter> waiter) noexcept:
            _lane { &lane }, _waiter { std::move(waiter) }
        {
        }
        LaneTurn(LaneTurn const&) = delete;
        LaneTurn& operator=(LaneTurn const&) = delete;
        LaneTurn(LaneTurn&&) = delete;
        LaneTurn& operator=(LaneTurn&&) = delete;
        ~LaneTurn() { _lane->leave(_waiter.get()); }

      private:
        DatagramLane* _lane;
        std::shared_ptr<DatagramLane::Waiter> _waiter;
    };
} // namespace

std::shared_ptr<DatagramLane::Waiter> DatagramLane::enter()
{
    auto const lock = std::scoped_lock { _mutex };
    if (_waiters.size() >= _capacity)
        return nullptr;
    auto waiter = std::make_shared<Waiter>(*_loop);
    if (_waiters.empty())
        waiter->turn.close();
    _waiters.push_back(waiter);
    return waiter;
}

core::async::Task<void> DatagramLane::awaitTurn(std::shared_ptr<Waiter> waiter)
{
    std::ignore = co_await waiter->turn.pop();
}

void DatagramLane::leave(Waiter const* waiter) noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    auto const found = std::ranges::find(_waiters, waiter, &std::shared_ptr<Waiter>::get);
    if (found == _waiters.end())
        return; // uncovered(lane-left-once)
    auto const wasOldest = found == _waiters.begin();
    _waiters.erase(found);
    if (wasOldest && !_waiters.empty())
        _waiters.front()->turn.close();
}

std::size_t DatagramLane::size() const
{
    auto const lock = std::scoped_lock { _mutex };
    return _waiters.size();
}

HostUdpSocket::HostUdpSocket(core::net::AddressFamily family,
                             std::shared_ptr<core::net::IAsyncDatagramSocket> socket,
                             SocketEnvironment const& environment,
                             std::unique_ptr<QuotaPlace> place):
    _core { std::make_shared<UdpCore>(
        family, std::move(socket), *environment.loop, environment.limits.maxQueuedDatagramOperations) },
    _place { std::move(place) }
{
}

HostUdpSocket::~HostUdpSocket()
{
    _core->socket->close();
}

std::tuple<std::size_t, std::size_t> HostUdpSocket::queued() const
{
    return { _core->sends.size(), _core->receives.size() };
}

typed::HostResult<UnitAnswer> HostUdpSocket::bind(typed::HostCall& /*call*/,
                                                  types::IpSocketAddress localAddress) noexcept
{
    auto const address = addressOf(localAddress);
    if (!checkAddress(AddressUse::UdpBind, _core->family, address))
        return UnitAnswer { std::unexpect, codeOf(SocketError::InvalidArgument) };
    // "invalid-state: The socket is already bound." core-cpp knows (a send or a connect binds implicitly).
    if (_core->socket->localEndpoint())
        return UnitAnswer { std::unexpect, codeOf(SocketError::InvalidState) };
    if (auto bound = _core->socket->bind(core::net::toEndpoint(address)); !bound)
        return UnitAnswer { std::unexpect, socketErrorCodeOf(bound.error()) };
    return Unit {};
}

typed::HostResult<UnitAnswer> HostUdpSocket::connect(typed::HostCall& /*call*/,
                                                     types::IpSocketAddress remoteAddress) noexcept
{
    auto const address = addressOf(remoteAddress);
    if (!checkAddress(AddressUse::UdpRemote, _core->family, address))
        return UnitAnswer { std::unexpect, codeOf(SocketError::InvalidArgument) };
    // "If the socket is already connected, some platforms (e.g. Linux) require a disconnect before connecting
    // to a different peer address." (WIT)
    if (_core->remote)
    {
        if (auto disconnected = _core->socket->connect(std::nullopt); !disconnected)
            // uncovered-begin(udp-disconnect-refused)
            return UnitAnswer { std::unexpect, socketErrorCodeOf(disconnected.error()) };
        // uncovered-end(udp-disconnect-refused)
        _core->remote.reset();
    }
    if (auto connected = _core->socket->connect(core::net::toEndpoint(address)); !connected)
        return UnitAnswer { std::unexpect, socketErrorCodeOf(connected.error()) };
    _core->remote = address;
    return Unit {};
}

typed::HostResult<UnitAnswer> HostUdpSocket::disconnect(typed::HostCall& /*call*/) noexcept
{
    if (!_core->remote)
        return UnitAnswer { std::unexpect, codeOf(SocketError::InvalidState) };
    if (auto disconnected = _core->socket->connect(std::nullopt); !disconnected)
        // uncovered-begin(udp-disconnect-refused)
        return UnitAnswer { std::unexpect, socketErrorCodeOf(disconnected.error()) };
    // uncovered-end(udp-disconnect-refused)
    _core->remote.reset();
    return Unit {};
}

core::async::Task<typed::HostResult<UnitAnswer>> HostUdpSocket::send(
    typed::HostCall /*call*/, std::vector<uint8_t> data, std::optional<types::IpSocketAddress> remoteAddress)
{
    // The core is shared: the operation keeps it while it waits for its turn.
    auto const core = _core;
    auto to = std::optional<core::net::ResolvedEndpoint> {};
    if (remoteAddress)
    {
        auto const address = addressOf(*remoteAddress);
        if (!checkAddress(AddressUse::UdpRemote, core->family, address))
            co_return UnitAnswer { std::unexpect, codeOf(SocketError::InvalidArgument) };
        // "The socket is in connected mode and remote-address is some value that does not match the address
        // passed to connect. (EISCONN)" — checked here: core-cpp answers it AddressError (the P13 map).
        if (core->remote && *core->remote != address)
            co_return UnitAnswer { std::unexpect, codeOf(SocketError::InvalidArgument) };
        if (!core->remote)
            to = core::net::toEndpoint(address);
    }
    else if (!core->remote)
        co_return UnitAnswer { std::unexpect, codeOf(SocketError::InvalidArgument) };

    // One that no network carries does not wait for its turn, which would keep it for nothing.
    if (data.size() > MaxDatagramPayload)
        co_return UnitAnswer { std::unexpect, codeOf(SocketError::DatagramTooLarge) };
    auto waiter = core->sends.enter();
    if (waiter == nullptr)
        co_return UnitAnswer { std::unexpect, codeOf(SocketError::OutOfMemory) };
    auto const turn = LaneTurn { core->sends, waiter };
    co_await core->sends.awaitTurn(waiter);
    auto payload = std::vector<std::byte>(data.size());
    std::ranges::transform(data, payload.begin(), [](uint8_t byte) { return static_cast<std::byte>(byte); });
    auto const sent = co_await core->socket->send(std::move(payload), to);
    if (!sent)
        co_return UnitAnswer { std::unexpect, socketErrorCodeOf(sent.error()) };
    co_return Unit {};
}

core::async::Task<typed::HostResult<DatagramAnswer>> HostUdpSocket::receive(typed::HostCall /*call*/)
{
    auto const core = _core;
    // "invalid-state: The socket has not been bound yet." Asked before the lane, so an unbound socket's
    // receive never waits.
    if (!core->socket->localEndpoint())
        co_return DatagramAnswer { std::unexpect, codeOf(SocketError::InvalidState) };
    auto waiter = core->receives.enter();
    if (waiter == nullptr)
        co_return DatagramAnswer { std::unexpect, codeOf(SocketError::OutOfMemory) };
    auto const turn = LaneTurn { core->receives, waiter };
    co_await core->receives.awaitTurn(waiter);
    auto received = co_await core->socket->receive(MaxDatagramBytes);
    if (!received)
        // uncovered-begin(udp-receive-refused)
        co_return DatagramAnswer { std::unexpect, socketErrorCodeOf(received.error()) };
    // uncovered-end(udp-receive-refused)
    auto from = witEndpointOf(received->from);
    if (!from)
        co_return DatagramAnswer { std::unexpect, std::move(from.error()) }; // uncovered(ip-endpoints-only)
    auto bytes = std::vector<uint8_t>(received->payload.size());
    std::ranges::transform(
        received->payload, bytes.begin(), [](std::byte byte) { return static_cast<uint8_t>(byte); });
    co_return Datagram { std::move(bytes), std::move(*from) };
}

typed::HostResult<std::expected<types::IpSocketAddress, types::ErrorCode>> HostUdpSocket::getLocalAddress(
    typed::HostCall& /*call*/) noexcept
{
    // Unbound: core-cpp's BadHandle, invalid-state.
    return witEndpointOf(_core->socket->localEndpoint());
}

typed::HostResult<std::expected<types::IpSocketAddress, types::ErrorCode>> HostUdpSocket::getRemoteAddress(
    typed::HostCall& /*call*/) noexcept
{
    if (!_core->remote)
        return std::expected<types::IpSocketAddress, types::ErrorCode> { std::unexpect,
                                                                         codeOf(SocketError::InvalidState) };
    return witEndpointOf(_core->socket->remoteEndpoint());
}

typed::HostResult<types::IpAddressFamily> HostUdpSocket::getAddressFamily(typed::HostCall& /*call*/) noexcept
{
    return witFamilyOf(_core->family);
}

typed::HostResult<std::expected<uint8_t, types::ErrorCode>> HostUdpSocket::getUnicastHopLimit(
    typed::HostCall& /*call*/) noexcept
{
    return readOption(*_core->socket, optionRow(UdpOptionRows, "unicast-hop-limit"))
        .transform([](uint64_t value) { return static_cast<uint8_t>(std::min<uint64_t>(value, 255)); });
}

typed::HostResult<UnitAnswer> HostUdpSocket::setUnicastHopLimit(typed::HostCall& /*call*/,
                                                                uint8_t value) noexcept
{
    return unitOf(writeOption(*_core->socket, optionRow(UdpOptionRows, "unicast-hop-limit"), value));
}

typed::HostResult<std::expected<uint64_t, types::ErrorCode>> HostUdpSocket::getReceiveBufferSize(
    typed::HostCall& /*call*/) noexcept
{
    return readOption(*_core->socket, optionRow(UdpOptionRows, "receive-buffer-size"));
}

typed::HostResult<UnitAnswer> HostUdpSocket::setReceiveBufferSize(typed::HostCall& /*call*/,
                                                                  uint64_t value) noexcept
{
    return unitOf(writeOption(*_core->socket, optionRow(UdpOptionRows, "receive-buffer-size"), value));
}

typed::HostResult<std::expected<uint64_t, types::ErrorCode>> HostUdpSocket::getSendBufferSize(
    typed::HostCall& /*call*/) noexcept
{
    return readOption(*_core->socket, optionRow(UdpOptionRows, "send-buffer-size"));
}

typed::HostResult<UnitAnswer> HostUdpSocket::setSendBufferSize(typed::HostCall& /*call*/,
                                                               uint64_t value) noexcept
{
    return unitOf(writeOption(*_core->socket, optionRow(UdpOptionRows, "send-buffer-size"), value));
}

} // namespace isoline::wasi::sockets
