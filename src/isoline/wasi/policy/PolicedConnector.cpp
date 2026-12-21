// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/policy/PolicedConnector.hpp>

#include <core/net/IpSocketAddress.hpp>
#include <core/net/NetError.hpp>
#include <core/net/SocketAddress.hpp>

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace isoline::wasi::policy
{

DialRefusals::DialRefusals(std::size_t capacity) noexcept: _capacity { std::max<std::size_t>(capacity, 1) }
{
}

void DialRefusals::record(std::string_view host, uint16_t port)
{
    auto const lock = std::scoped_lock { _mutex };
    if (_records.size() == _capacity)
        _records.pop_front();
    _records.push_back(Record { .host = std::string { host }, .port = port });
}

DialVerdict DialRefusals::take(std::string_view host, uint16_t port)
{
    auto const lock = std::scoped_lock { _mutex };
    auto const found = std::ranges::find_if(
        _records, [&](Record const& record) { return record.port == port && record.host == host; });
    if (found == _records.end())
        return DialVerdict::NotRefused;
    _records.erase(found);
    return DialVerdict::DestinationDenied;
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
                co_return std::unexpected { core::net::makeNetError(core::net::NetErrorCode::AddressError) };
            co_return std::vector<core::net::ResolvedEndpoint> { *literal };
        }
        auto resolved = co_await resolver->resolve(std::move(host), port, loop);
        if (!resolved && resolved.error().code == core::net::NetErrorCode::PermissionDenied)
            co_return std::unexpected { core::net::makeNetError(
                core::net::NetErrorCode::AddressError, 0, "the network policy denies looking this name up") };
        co_return resolved;
    }

    /// The literals of @p candidates a Connect row of @p policy admits, in order (D2).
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
                continue;
            address->port = port;
            if (policy.permits(NetworkOperation::Connect, *address))
                literals.push_back(core::net::formatPeerAddress(candidate));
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
                         NetworkPolicy policy,
                         DialRefusals& refusals) noexcept:
            _inner { &inner },
            _resolver { &resolver },
            _loop { &loop },
            _policy { std::move(policy) },
            _refusals { &refusals }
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
            {
                _refusals->record(host, port);
                co_return std::unexpected { core::net::makeNetError(
                    core::net::NetErrorCode::PermissionDenied,
                    0,
                    "the network policy denies every address of " + host) };
            }
            auto failure = core::net::makeNetError(core::net::NetErrorCode::Timeout);
            for (auto const& literal: literals)
            {
                auto attempt = options;
                if (deadline)
                {
                    auto const left =
                        std::chrono::ceil<std::chrono::milliseconds>(*deadline - _loop->clock().now());
                    if (left <= std::chrono::milliseconds::zero())
                        break;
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
        DialRefusals* _refusals;
    };
} // namespace

std::unique_ptr<core::net::IConnector> makePolicedConnector(core::net::IConnector& inner,
                                                            core::net::IAsyncAddressResolver& resolver,
                                                            core::net::EventLoop& loop,
                                                            NetworkPolicy policy,
                                                            DialRefusals& refusals)
{
    return std::make_unique<PolicedConnector>(inner, resolver, loop, std::move(policy), refusals);
}

} // namespace isoline::wasi::policy
