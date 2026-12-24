// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:sockets' addresses (P14b Tasks 7, 9): the WIT's ip-socket-address and ip-address-family to and from
// core-cpp's, and the argument checks a bind, connect or send makes before the policy or the operating system
// sees the address (D2: an IPv4-mapped address is invalid-argument, whatever the policy). Flow info passes
// unchanged: core-cpp's IpSocketAddress holds it in host order per RFC 3493 (the P13 map's note; wasmtime
// passes sin6_flowinfo raw, so a non-zero flow label differs from it).

#include <core/net/IpSocketAddress.hpp>
#include <core/net/NetError.hpp>
#include <core/net/SocketAddress.hpp>

#include <array>
#include <cstdint>
#include <expected>

#include <isoline/wasi/generated/sockets/types.hpp>
#include <isoline/wasi/sockets/ErrorMapping.hpp>

namespace isoline::wasi::sockets
{

/// Where an address is used: each AddressCheckRows row names the uses it checks.
enum class AddressUse : uint8_t
{
    TcpBind = 1U << 0U,   ///< tcp-socket.bind's local address.
    TcpRemote = 1U << 1U, ///< tcp-socket.connect's remote address.
    UdpBind = 1U << 2U,   ///< udp-socket.bind's local address.
    UdpRemote = 1U << 3U, ///< udp-socket.connect's and send's remote address.
};

/// What makes an address invalid for a use.
enum class AddressRule : uint8_t
{
    WrongFamily, ///< Not the socket's family (EAFNOSUPPORT).
    Ipv4Mapped,  ///< An IPv4-mapped IPv6 address (`::ffff:a.b.c.d`; EINVAL).
    NotUnicast,  ///< A multicast or the IPv4 broadcast address (EINVAL).
    Unspecified, ///< `0.0.0.0` or `::` as a remote (EADDRNOTAVAIL on Windows).
    PortZero,    ///< Port 0 as a remote (EADDRNOTAVAIL on Windows).
};

/// One check: a rule and the uses it applies to (a mask of AddressUse).
struct AddressCheckRow
{
    AddressRule rule = AddressRule::WrongFamily; ///< What it refuses.
    uint8_t uses = 0;                            ///< Where: AddressUse bits.
};

/// Every argument check, in the order they run; each refusal is invalid-argument (the WIT's "Typical errors"
/// of bind, connect and send).
inline constexpr auto AddressCheckRows = std::to_array<AddressCheckRow>({
    { .rule = AddressRule::WrongFamily, .uses = 0b1111 },
    { .rule = AddressRule::Ipv4Mapped, .uses = 0b1111 },
    { .rule = AddressRule::NotUnicast, .uses = 0b0011 },
    { .rule = AddressRule::Unspecified, .uses = 0b1010 },
    { .rule = AddressRule::PortZero, .uses = 0b1010 },
});

/// @return core-cpp's family of @p family.
[[nodiscard]] core::net::AddressFamily familyOf(generated::sockets::types::IpAddressFamily family) noexcept;

/// @return The WIT's family of @p family.
[[nodiscard]] generated::sockets::types::IpAddressFamily witFamilyOf(
    core::net::AddressFamily family) noexcept;

/// @return core-cpp's form of @p address.
[[nodiscard]] core::net::IpSocketAddress addressOf(generated::sockets::types::IpSocketAddress const& address);

/// @return The WIT's form of @p address.
[[nodiscard]] generated::sockets::types::IpSocketAddress witAddressOf(
    core::net::IpSocketAddress const& address);

/// The WIT form of what an endpoint query answered.
/// @param endpoint The endpoint; or why there is none.
/// @return Its address; or the error-code of the failure, invalid-state for an endpoint that is no IP one.
[[nodiscard]] std::expected<generated::sockets::types::IpSocketAddress, generated::sockets::types::ErrorCode>
witEndpointOf(std::expected<core::net::ResolvedEndpoint, core::net::NetError> const& endpoint);

/// Checks @p address for @p use by AddressCheckRows.
/// @param use Where it is used.
/// @param family The socket's family.
/// @param address The address.
/// @return The first rule it breaks; or nothing when it passes.
[[nodiscard]] std::expected<void, AddressRule> checkAddress(
    AddressUse use, core::net::AddressFamily family, core::net::IpSocketAddress const& address) noexcept;

} // namespace isoline::wasi::sockets
