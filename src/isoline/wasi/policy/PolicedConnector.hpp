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

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#include <isoline/wasi/policy/NetworkPolicy.hpp>

namespace isoline::wasi::policy
{

/// What the policed connector decided about a dial, beyond what its NetError says.
enum class DialVerdict : uint8_t
{
    NotRefused,        ///< The policy refused nothing (the dial may still have failed).
    DestinationDenied, ///< Every address the host stands for was denied: `destination-IP-prohibited`.
};

/// The policed connector's refusals of destinations (D2), for the wasi:http client to name.
///
/// core::http's client reports a connector's refusal as `internal-error`, so the connector records each one
/// here by the host and port it was asked for, and the client takes the record back when its request failed.
/// A record is taken once; at most @c capacity are kept, the oldest dropped first, so that refusals nobody
/// takes (a dial whose request was cancelled) cannot grow it. Thread-safe.
class DialRefusals
{
  public:
    /// @param capacity The most records kept; at least 1.
    explicit DialRefusals(std::size_t capacity = 64) noexcept;

    /// Records that a dial of @p host : @p port was denied.
    void record(std::string_view host, uint16_t port);

    /// Takes the record of a denied dial of @p host : @p port, if there is one.
    /// @return DestinationDenied when there was one; NotRefused otherwise.
    [[nodiscard]] DialVerdict take(std::string_view host, uint16_t port);

  private:
    /// One refusal.
    struct Record
    {
        std::string host; ///< The host the dial was asked for.
        uint16_t port;    ///< Its port.
    };

    std::size_t _capacity;
    std::mutex _mutex;
    std::deque<Record> _records;
};

/// Decorates @p inner (D3): resolves a name through @p resolver (policed: a refused lookup is
/// NetErrorCode::AddressError, which core::http reports as `DNS-error` without a response code), checks
/// Connect for each address in the resolver's order (an IPv4-mapped address as its IPv4 address), and dials
/// the admitted ones as literals through @p inner, one after another, within the dial's one budget. An IP
/// literal is no lookup: it is checked as it is. When no address is admitted, nothing is dialled: the dial is
/// NetErrorCode::PermissionDenied, recorded in @p refusals.
/// @param inner The connector that dials; outlives the result.
/// @param resolver The policed resolver; outlives the result.
/// @param loop Where lookups deliver their answers, and whose clock measures the budget; outlives the result.
/// @param policy The WasiHost's network policy.
/// @param refusals Where a denied destination is recorded; outlives the result.
/// @return The connector.
[[nodiscard]] std::unique_ptr<core::net::IConnector> makePolicedConnector(
    core::net::IConnector& inner,
    core::net::IAsyncAddressResolver& resolver,
    core::net::EventLoop& loop,
    NetworkPolicy policy,
    DialRefusals& refusals);

} // namespace isoline::wasi::policy
