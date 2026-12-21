// SPDX-License-Identifier: Apache-2.0
#pragma once
// The connector seam (P14b D3): every connection the wasi:http client dials passes the WasiHost's network
// policy. A name is resolved through the policed resolver (its lookup rules), each address it resolves to is
// checked as a Connect (an IPv4-mapped one as its IPv4 address, D2), and only an admitted address is dialled,
// as a literal, so that no second lookup can answer differently (DNS rebinding stays closed). TLS still
// verifies the host the request named: the HTTP client binds it, not the connector.

#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/IAsyncAddressResolver.hpp>
#include <core/net/IConnector.hpp>

#include <cstdint>
#include <memory>
#include <string_view>

#include <isoline/wasi/policy/NetworkPolicy.hpp>

namespace isoline::wasi::policy
{

/// What the policed connector decided about a dial, beyond what its NetError's code says.
enum class DialVerdict : uint8_t
{
    NotRefused,        ///< The policy refused nothing (the dial may still have failed).
    DestinationDenied, ///< Every address the host stands for was denied: `destination-IP-prohibited`.
};

/// The context of the NetError a dial denied outright fails with, before the host's name. core::http reports
/// a connector's refusal as `internal-error` with the NetError's words as its detail, so the verdict travels
/// with the dial's own failure (dialVerdictOf()): no record shared between dials, or between the stores of
/// one WasiHost, can attribute one request's refusal to another.
inline constexpr auto DeniedDestinationContext =
    std::string_view { "the network policy denies every address of " };

/// The verdict on a dial that failed with @p detail (core::http's HttpError::detail).
[[nodiscard]] DialVerdict dialVerdictOf(std::string_view detail) noexcept;

/// Decorates @p inner (D3): resolves a name through @p resolver (policed: a refused lookup is
/// NetErrorCode::AddressError, which core::http reports as `DNS-error` without a response code), checks
/// Connect for each address in the resolver's order (an IPv4-mapped address as its IPv4 address), and dials
/// the admitted ones as literals through @p inner, one after another, within the dial's one budget. An IP
/// literal is no lookup: it is checked as it is. An unspecified, multicast or broadcast address is never
/// admitted, whatever a rule says (sockets::AddressCheckRows' NotUnicast and Unspecified, as a socket's
/// connect refuses them), and a link-local IPv6 address is dialled with its zone. When no address is
/// admitted, nothing is dialled: the dial is NetErrorCode::PermissionDenied, its context
/// DeniedDestinationContext.
/// @param inner The connector that dials; outlives the result.
/// @param resolver The policed resolver; outlives the result.
/// @param loop Where lookups deliver their answers, and whose clock measures the budget; outlives the result.
/// @param policy The WasiHost's network policy.
/// @return The connector.
[[nodiscard]] std::unique_ptr<core::net::IConnector> makePolicedConnector(
    core::net::IConnector& inner,
    core::net::IAsyncAddressResolver& resolver,
    core::net::EventLoop& loop,
    NetworkPolicy policy);

} // namespace isoline::wasi::policy
