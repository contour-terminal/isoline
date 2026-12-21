// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/policy/PolicedConnector.hpp>

#include <core/net/IpSocketAddress.hpp>
#include <core/net/NetError.hpp>
#include <core/net/SocketAddress.hpp>

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace isoline::wasi::policy
{

DialVerdict dialVerdictOf(std::string_view detail) noexcept
{
    return detail.contains(DeniedDestinationContext) ? DialVerdict::DestinationDenied
                                                     : DialVerdict::NotRefused;
}

namespace
{
    /// The endpoints @p host stands for: itself when it is an IP literal (no lookup), else what @p resolver
    /// answers. A refused lookup is AddressError: core::http reports it as `DNS-error` (D2).
    [[nodiscard]] core::async::Task<core::net::ResolveResult> candidatesOf(
        core::net::IAsyncAddressResolver* resolver,
        core::net::EventLoop* loop,
        std::string host,
        uint16_t port)
    {
        if (parseIpAddress(host))
        {
            auto literal = core::net::detail::endpointOfLiteral(host, port);
            if (!literal)
                // uncovered-begin(literal-parsed-twice)
                co_return std::unexpected { core::net::makeNetError(core::net::NetErrorCode::AddressError) };
            // uncovered-end(literal-parsed-twice)
            co_return std::vector<core::net::ResolvedEndpoint> { *literal };
        }
        auto resolved = co_await resolver->resolve(std::move(host), port, loop);
        if (!resolved && resolved.error().code == core::net::NetErrorCode::PermissionDenied)
            co_return std::unexpected { core::net::makeNetError(
                core::net::NetErrorCode::AddressError, 0, "the network policy denies looking this name up") };
        co_return resolved;
    }

    /// The literal @p candidate is dialled as: a link-local IPv6 address with its zone (`fe80::1%3`), which
    /// the inner connector's numeric lookup keeps (core-cpp's own literal parser refuses a zone, as the
    /// address would lose it).
    [[nodiscard]] std::string literalOf(core::net::ResolvedEndpoint const& candidate,
                                        core::net::IpSocketAddress const& address)
    {
        auto literal = core::net::formatPeerAddress(candidate);
        if (std::holds_alternative<core::net::Ipv6Address>(address.address) && address.scopeId != 0)
            literal += "%" + std::to_string(address.scopeId);
        return literal;
    }

    /// The literals of @p candidates a Connect row of @p policy admits, in order (D2); never one no host can
    /// be connected to (an unspecified, multicast or broadcast address).
    [[nodiscard]] std::vector<std::string> admitted(
        NetworkPolicy const& policy,
        std::vector<core::net::ResolvedEndpoint> const& candidates,
        uint16_t port)
    {
        auto literals = std::vector<std::string> {};
        for (auto const& candidate: candidates)
        {
            auto address = core::net::toIpSocketAddress(candidate);
            if (!address)
                continue; // uncovered(ip-endpoints-only)
            address->port = port;
            if (isUnspecifiedAddress(*address) || isNotUnicastAddress(*address))
                continue;
            if (policy.permits(NetworkOperation::Connect, *address))
                literals.push_back(literalOf(candidate, *address));
        }
        return literals;
    }

    /// The connector makePolicedConnector() makes.
    class PolicedConnector final: public core::net::IConnector
    {
      public:
        PolicedConnector(core::net::IConnector& inner,
                         core::net::IAsyncAddressResolver& resolver,
                         core::net::EventLoop& loop,
                         NetworkPolicy policy) noexcept:
            _inner { &inner }, _resolver { &resolver }, _loop { &loop }, _policy { std::move(policy) }
        {
        }

        [[nodiscard]] core::async::Task<core::net::SocketResult> connect(
            std::string host, std::uint16_t port, core::net::DialOptions options) override
        {
            auto const deadline = options.connectTimeout > std::chrono::milliseconds::zero()
                                      ? std::optional { _loop->clock().now() + options.connectTimeout }
                                      : std::nullopt;
            auto candidates = co_await candidatesOf(_resolver, _loop, host, port);
            if (!candidates)
                co_return std::unexpected { std::move(candidates.error()) };
            auto const literals = admitted(_policy, *candidates, port);
            if (literals.empty())
                co_return std::unexpected { core::net::makeNetError(core::net::NetErrorCode::PermissionDenied,
                                                                    0,
                                                                    std::string { DeniedDestinationContext }
                                                                        + host) };
            auto failure = core::net::makeNetError(core::net::NetErrorCode::Timeout);
            for (auto const& literal: literals)
            {
                auto attempt = options;
                if (deadline)
                {
                    auto const left =
                        std::chrono::ceil<std::chrono::milliseconds>(*deadline - _loop->clock().now());
                    if (left <= std::chrono::milliseconds::zero())
                        break; // uncovered(deadline-spent-between-attempts)
                    attempt.connectTimeout = left;
                }
                auto dialled = co_await _inner->connect(literal, port, attempt);
                if (dialled)
                    co_return dialled;
                failure = std::move(dialled.error());
            }
            co_return std::unexpected { std::move(failure) };
        }

      private:
        core::net::IConnector* _inner;
        core::net::IAsyncAddressResolver* _resolver;
        core::net::EventLoop* _loop;
        NetworkPolicy _policy;
    };
} // namespace

std::unique_ptr<core::net::IConnector> makePolicedConnector(core::net::IConnector& inner,
                                                            core::net::IAsyncAddressResolver& resolver,
                                                            core::net::EventLoop& loop,
                                                            NetworkPolicy policy)
{
    return std::make_unique<PolicedConnector>(inner, resolver, loop, std::move(policy));
}

} // namespace isoline::wasi::policy
