// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/policy/PolicedConnector.hpp>

#include <core/net/IpSocketAddress.hpp>
#include <core/net/NetError.hpp>
#include <core/net/SocketAddress.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace isoline::wasi::policy
{

namespace
{
    /// How far a candidate's failure got, which decides whose failure a dial of several reports: a higher
    /// reach outranks a lower one, and within one the LAST failure wins. Ordered lowest first, as core::net's
    /// own dial ranks its candidates (core-cpp#153), so that a name the policy polices fails as one it does
    /// not.
    enum class Reach : uint8_t
    {
        Local,   ///< Never left this machine: no IPv6 (Unsupported), out of descriptors, an OS error.
        Denied,  ///< A rule refused the address, not the peer (PermissionDenied): the policy's or the OS's.
        Network, ///< Reached the network or the peer, which answered or failed to.
    };

    struct ReachRow
    {
        core::net::NetErrorCode code;
        Reach reach;
    };

    /// A candidate's failure, by its code. Every code not listed is Reach::Local.
    ///
    /// The twin of core-cpp's private `CandidateReachRows` (core/net/ConnectFlow.cpp), which ranks the
    /// candidates of core::net's own dial: keep the two in step until core-cpp exports a reach lookup this
    /// table can be replaced by.
    constexpr auto ReachRows = std::array {
        ReachRow { .code = core::net::NetErrorCode::PermissionDenied, .reach = Reach::Denied },
        ReachRow { .code = core::net::NetErrorCode::ConnRefused, .reach = Reach::Network },
        ReachRow { .code = core::net::NetErrorCode::ConnReset, .reach = Reach::Network },
        ReachRow { .code = core::net::NetErrorCode::Eof, .reach = Reach::Network },
        ReachRow { .code = core::net::NetErrorCode::HostUnreach, .reach = Reach::Network },
        ReachRow { .code = core::net::NetErrorCode::Timeout, .reach = Reach::Network },
    };

    /// @return How far a candidate that failed with @p code got.
    [[nodiscard]] constexpr Reach reachOf(core::net::NetErrorCode code) noexcept
    {
        auto const row = std::ranges::find(ReachRows, code, &ReachRow::code);
        return row != ReachRows.end() ? row->reach : Reach::Local;
    }

    /// The failure a dial of several candidates reports: of those offered, the last of the furthest reach.
    class FurthestFailure
    {
      public:
        /// Keeps @p error unless a failure that got further was offered before it.
        void offer(core::net::NetError error)
        {
            auto const reach = reachOf(error.code);
            if (_reach && reach < *_reach)
                return;
            _failure = std::move(error);
            _reach = reach;
        }

        /// @return The failure to report: a Timeout until one was offered.
        [[nodiscard]] core::net::NetError take() && { return std::move(_failure); }

      private:
        core::net::NetError _failure = core::net::makeNetError(core::net::NetErrorCode::Timeout);
        std::optional<Reach> _reach;
    };

    /// Whether the policy admits a candidate.
    enum class Admission : uint8_t
    {
        Denied,   ///< A Connect rule does not admit it, or no host can be connected to it.
        Admitted, ///< Dialled.
    };

    /// A candidate address of a dial: the literal it is dialled as, and whether the policy admits it.
    struct Candidate
    {
        std::string literal;
        Admission admission;
    };

    /// The context of the NetError a dial denied outright fails with, before the host's name: words for a
    /// reader, never matched (core::http reports the dial by its code, PermissionDenied).
    constexpr auto DeniedDestinationContext =
        std::string_view { "the network policy denies every address of " };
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

    /// @p endpoints in order, each with whether a Connect row of @p policy admits it (D2); never one no host
    /// can be connected to (an unspecified, multicast or broadcast address).
    [[nodiscard]] std::vector<Candidate> admissionsOf(
        NetworkPolicy const& policy, std::vector<core::net::ResolvedEndpoint> const& endpoints, uint16_t port)
    {
        auto candidates = std::vector<Candidate> {};
        for (auto const& endpoint: endpoints)
        {
            auto address = core::net::toIpSocketAddress(endpoint);
            if (!address)
                continue;
            address->port = port;
            auto const admitted = !isUnspecifiedAddress(*address) && !isNotUnicastAddress(*address)
                                  && policy.permits(NetworkOperation::Connect, *address);
            candidates.push_back(
                Candidate { .literal = literalOf(endpoint, *address),
                            .admission = admitted ? Admission::Admitted : Admission::Denied });
        }
        return candidates;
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
            auto endpoints = co_await candidatesOf(_resolver, _loop, host, port);
            if (!endpoints)
                co_return std::unexpected { std::move(endpoints.error()) };
            auto const candidates = admissionsOf(_policy, *endpoints, port);
            // An answer without an IP address leaves nothing for the policy to deny: the name did not
            // resolve.
            if (candidates.empty())
                co_return std::unexpected { core::net::makeNetError(
                    core::net::NetErrorCode::AddressError, 0, host + " resolved to no IP address") };
            if (std::ranges::none_of(candidates, [](Candidate const& candidate) noexcept {
                    return candidate.admission == Admission::Admitted;
                }))
                co_return std::unexpected { core::net::makeNetError(core::net::NetErrorCode::PermissionDenied,
                                                                    0,
                                                                    std::string { DeniedDestinationContext }
                                                                        + host) };
            auto failure = FurthestFailure {};
            for (auto const& [literal, admission]: candidates)
            {
                if (admission == Admission::Denied)
                {
                    failure.offer(core::net::makeNetError(core::net::NetErrorCode::PermissionDenied,
                                                          0,
                                                          "the network policy denies " + literal));
                    continue;
                }
                auto attempt = options;
                if (deadline)
                {
                    auto const left =
                        std::chrono::ceil<std::chrono::milliseconds>(*deadline - _loop->clock().now());
                    if (left <= std::chrono::milliseconds::zero())
                    {
                        failure.offer(
                            core::net::makeNetError(core::net::NetErrorCode::Timeout,
                                                    0,
                                                    std::format("connect to {}:{} timed out after {} ms",
                                                                host,
                                                                port,
                                                                options.connectTimeout.count())));
                        break;
                    }
                    attempt.connectTimeout = left;
                }
                auto dialled = co_await _inner->connect(literal, port, attempt);
                if (dialled)
                    co_return dialled;
                failure.offer(std::move(dialled.error()));
            }
            co_return std::unexpected { std::move(failure).take() };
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
