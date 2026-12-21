// SPDX-License-Identifier: Apache-2.0
#pragma once
// The socket seam (P14b D3): the one place in isoline::wasi that opens TCP and UDP sockets, and that checks
// every bind, connect, listen and send of the sockets it returns against the WasiHost's network policy before
// the operating system is asked (the lint wasi-no-ambient-io holds every other source to that).

#include <core/net/EventLoop.hpp>
#include <core/net/IAsyncDatagramSocket.hpp>
#include <core/net/ITcpSocket.hpp>
#include <core/net/IpSocketAddress.hpp>
#include <core/net/NetError.hpp>

#include <expected>
#include <memory>

#include <isoline/wasi/policy/NetworkPolicy.hpp>

namespace isoline::wasi::policy
{

/// Opens the sockets wasi:sockets hands the guest (D3). Shared ownership below the WIT handle (D4): a stream
/// may keep its socket after the guest dropped the handle.
class ISocketFactory
{
  public:
    ISocketFactory() = default;
    virtual ~ISocketFactory() = default;
    ISocketFactory(ISocketFactory const&) = delete;
    ISocketFactory& operator=(ISocketFactory const&) = delete;
    ISocketFactory(ISocketFactory&&) = delete;
    ISocketFactory& operator=(ISocketFactory&&) = delete;

    /// Opens an unbound TCP socket of @p family.
    /// @param family The address family.
    /// @return The socket; or why it could not be opened.
    [[nodiscard]] virtual std::expected<std::shared_ptr<core::net::ITcpSocket>, core::net::NetError> openTcp(
        core::net::AddressFamily family) = 0;

    /// Opens an unbound UDP socket of @p family.
    /// @param family The address family.
    /// @return The socket; or why it could not be opened.
    [[nodiscard]] virtual std::expected<std::shared_ptr<core::net::IAsyncDatagramSocket>, core::net::NetError>
    openUdp(core::net::AddressFamily family) = 0;
};

/// Real sockets on @p loop, each operation checked against @p policy on the returned objects: a bind as Bind
/// of its address, a TCP or UDP connect and a UDP send to an explicit remote as Connect of the remote, a
/// listen as Listen of the bound address, an unbound listen per ImplicitBindRows. A refusal is
/// NetErrorCode::PermissionDenied, and nothing reaches the operating system. An address that is not IPv4 or
/// IPv6 is refused the same way.
/// @param loop Where the sockets run; outlives the factory and every socket it opens.
/// @param policy The WasiHost's network policy.
/// @return The factory.
[[nodiscard]] std::unique_ptr<ISocketFactory> makePolicedSocketFactory(core::net::EventLoop& loop,
                                                                       NetworkPolicy policy);

} // namespace isoline::wasi::policy
