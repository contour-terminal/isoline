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

#include <memory>

#include <isoline/wasi/policy/NetworkPolicy.hpp>

namespace isoline::wasi::policy
{

/// Decorates @p inner (D3): resolves a name through @p resolver (policed: a refused lookup is
/// NetErrorCode::AddressError, which core::http reports as `DNS-error` without a response code), checks
/// Connect for each address in the resolver's order (an IPv4-mapped address as its IPv4 address), and dials
/// the admitted ones as literals through @p inner, one after another, within the dial's one budget. An IP
/// literal is no lookup: it is checked as it is. An unspecified, multicast or broadcast address is never
/// admitted, whatever a rule says (sockets::AddressCheckRows' NotUnicast and Unspecified, as a socket's
/// connect refuses them), and a link-local IPv6 address is dialled with its zone. A denied address is
/// NetErrorCode::PermissionDenied without a dial, which core::http reports as `destination-IP-prohibited` by
/// that code (#449); when no address is admitted, nothing is dialled at all. Of several candidates' failures
/// the one that got furthest is reported, as core::net's own dial ranks them: one that reached the network or
/// the peer over a denial over one of this machine's own, and the last within a rank.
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
