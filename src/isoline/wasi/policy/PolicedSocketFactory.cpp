// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/policy/PolicedSocketFactory.hpp>

#include <core/async/Task.hpp>
#include <core/net/IListener.hpp>
#include <core/net/ISocket.hpp>
#include <core/net/SocketAddress.hpp>
#include <core/net/SocketOption.hpp>

#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <utility>
#include <vector>

#include <isoline/wasi/policy/ImplicitBindRows.hpp>

namespace isoline::wasi::policy
{

namespace
{
    using core::net::AddressFamily;
    using core::net::IpSocketAddress;
    using core::net::NetError;
    using core::net::NetErrorCode;
    using core::net::ResolvedEndpoint;

    /// The words of @p operation in a refusal.
    [[nodiscard]] constexpr std::string_view wordOf(NetworkOperation operation) noexcept
    {
        switch (operation)
        {
            case NetworkOperation::Connect: return "connect to";
            case NetworkOperation::Bind: return "bind";
            case NetworkOperation::Listen: return "listen on";
        }
        return "use"; // uncovered(exhaustive-switch)
    }

    /// Checks @p operation on @p endpoint against @p policy.
    /// @return Nothing when admitted; PermissionDenied, naming what was refused, when not, or when @p
    /// endpoint is
    ///         no IPv4 or IPv6 address.
    [[nodiscard]] std::expected<void, NetError> check(NetworkPolicy const& policy,
                                                      NetworkOperation operation,
                                                      ResolvedEndpoint const& endpoint)
    {
        auto const address = core::net::toIpSocketAddress(endpoint);
        if (!address)
            // uncovered-begin(ip-endpoints-only)
            return std::unexpected { core::net::makeNetError(
                NetErrorCode::PermissionDenied,
                0,
                std::format("the network policy checks IP addresses only: not allowed to {} a {} endpoint",
                            wordOf(operation),
                            address.error().toString())) };
        // uncovered-end(ip-endpoints-only)
        if (policy.permits(operation, *address))
            return {};
        return std::unexpected { core::net::makeNetError(
            NetErrorCode::PermissionDenied,
            0,
            std::format("the network policy does not allow to {} {}",
                        wordOf(operation),
                        core::net::formatPeerAddress(endpoint))) };
    }

    /// A task that answers @p error at once.
    template <typename T>
    [[nodiscard]] core::async::Task<std::expected<T, NetError>> refused(NetError error)
    {
        co_return std::unexpected { std::move(error) };
    }

    /// The family's wildcard address at port 0: what an implicit bind binds.
    [[nodiscard]] IpSocketAddress wildcardOf(AddressFamily family) noexcept
    {
        if (family == AddressFamily::Ipv6)
            return IpSocketAddress { .address = core::net::Ipv6Address {} };
        return IpSocketAddress { .address = core::net::Ipv4Address {} };
    }

    /// A TCP socket whose bind, connect and listen the policy checks first (D2, D3).
    class PolicedTcpSocket final: public core::net::ITcpSocket
    {
      public:
        PolicedTcpSocket(std::unique_ptr<core::net::ITcpSocket> inner,
                         AddressFamily family,
                         std::shared_ptr<NetworkPolicy const> policy) noexcept:
            _inner { std::move(inner) }, _family { family }, _policy { std::move(policy) }
        {
        }

        [[nodiscard]] std::expected<void, NetError> bind(ResolvedEndpoint const& local) override
        {
            return check(*_policy, NetworkOperation::Bind, local).and_then([&] {
                return _inner->bind(local);
            });
        }

        [[nodiscard]] core::async::Task<core::net::SocketResult> connect(ResolvedEndpoint remote) override
        {
            // The implicit bind of an unbound socket is the kernel's ephemeral source: the Connect check
            // governs it (ImplicitBindRows).
            static_assert(implicitBindCheckOf("tcp-socket.connect") == ImplicitBindCheck::NotChecked);
            if (auto admitted = check(*_policy, NetworkOperation::Connect, remote); !admitted)
                return refused<std::unique_ptr<core::net::ISocket>>(std::move(admitted.error()));
            return _inner->connect(remote);
        }

        [[nodiscard]] std::expected<std::unique_ptr<core::net::IListener>, NetError> listen(
            uint32_t backlog) override
        {
            if (!_inner->localEndpoint())
            {
                static_assert(implicitBindCheckOf("tcp-socket.listen")
                              == ImplicitBindCheck::BindWildcardThenListen);
                // Unbound (or consumed, which the inner socket then answers): the host binds explicitly,
                // checked as a Bind of the family's wildcard at port 0 (D2).
                auto const wildcard = core::net::toEndpoint(wildcardOf(_family));
                if (auto bound = bind(wildcard); !bound)
                    return std::unexpected { std::move(bound.error()) };
            }
            auto const local = _inner->localEndpoint();
            if (!local)
                return std::unexpected { local.error() }; // uncovered(local-endpoint-of-open-socket)
            return check(*_policy, NetworkOperation::Listen, *local).and_then([&] {
                return _inner->listen(backlog);
            });
        }

        [[nodiscard]] std::expected<ResolvedEndpoint, NetError> localEndpoint() const override
        {
            return _inner->localEndpoint();
        }

        [[nodiscard]] std::expected<uint64_t, NetError> option(core::net::SocketOption option) const override
        {
            return _inner->option(option);
        }

        [[nodiscard]] std::expected<void, NetError> setOption(core::net::SocketOption option,
                                                              uint64_t value) override
        {
            return _inner->setOption(option, value);
        }

      private:
        std::unique_ptr<core::net::ITcpSocket> _inner;
        AddressFamily _family;
        std::shared_ptr<NetworkPolicy const> _policy; ///< Shared: the socket may outlive its factory (D4).
    };

    /// A UDP socket whose bind, connect and sends to an explicit remote the policy checks first (D2, D3).
    class PolicedDatagramSocket final: public core::net::IAsyncDatagramSocket
    {
      public:
        PolicedDatagramSocket(std::unique_ptr<core::net::IAsyncDatagramSocket> inner,
                              std::shared_ptr<NetworkPolicy const> policy) noexcept:
            _inner { std::move(inner) }, _policy { std::move(policy) }
        {
        }

        [[nodiscard]] std::expected<void, NetError> bind(ResolvedEndpoint const& local) override
        {
            return check(*_policy, NetworkOperation::Bind, local).and_then([&] {
                return _inner->bind(local);
            });
        }

        [[nodiscard]] std::expected<void, NetError> connect(std::optional<ResolvedEndpoint> remote) override
        {
            static_assert(implicitBindCheckOf("udp-socket.connect") == ImplicitBindCheck::NotChecked);
            if (remote)
                if (auto admitted = check(*_policy, NetworkOperation::Connect, *remote); !admitted)
                    return admitted;
            return _inner->connect(remote);
        }

        [[nodiscard]] core::async::Task<std::expected<core::net::AsyncDatagram, NetError>> receive(
            std::size_t maxBytes) override
        {
            return _inner->receive(maxBytes);
        }

        [[nodiscard]] core::async::Task<std::expected<void, NetError>> send(
            std::vector<std::byte> payload, std::optional<ResolvedEndpoint> to) override
        {
            // Each datagram to an explicit remote is a Connect check: no per-destination cache, which would
            // grow per destination (D2). Without one, the connected remote was checked at its connect.
            static_assert(implicitBindCheckOf("udp-socket.send") == ImplicitBindCheck::NotChecked);
            if (to)
                if (auto admitted = check(*_policy, NetworkOperation::Connect, *to); !admitted)
                    return refused<void>(std::move(admitted.error()));
            return _inner->send(std::move(payload), to);
        }

        [[nodiscard]] std::expected<ResolvedEndpoint, NetError> localEndpoint() const override
        {
            return _inner->localEndpoint();
        }

        [[nodiscard]] std::expected<ResolvedEndpoint, NetError> remoteEndpoint() const override
        {
            return _inner->remoteEndpoint();
        }

        [[nodiscard]] std::expected<uint64_t, NetError> option(core::net::SocketOption option) const override
        {
            return _inner->option(option);
        }

        [[nodiscard]] std::expected<void, NetError> setOption(core::net::SocketOption option,
                                                              uint64_t value) override
        {
            return _inner->setOption(option, value);
        }

        void close() noexcept override { _inner->close(); }

      private:
        std::unique_ptr<core::net::IAsyncDatagramSocket> _inner;
        std::shared_ptr<NetworkPolicy const> _policy; ///< Shared: the socket may outlive its factory (D4).
    };

    /// The factory: the policy is shared with every socket it opened, each of which may outlive it (D4).
    class PolicedSocketFactory final: public ISocketFactory
    {
      public:
        PolicedSocketFactory(core::net::EventLoop& loop, NetworkPolicy policy):
            _loop { &loop }, _policy { std::make_shared<NetworkPolicy const>(std::move(policy)) }
        {
        }

        [[nodiscard]] std::expected<std::shared_ptr<core::net::ITcpSocket>, NetError> openTcp(
            AddressFamily family) override
        {
            return core::net::openTcpSocket(*_loop, family)
                .transform([&](std::unique_ptr<core::net::ITcpSocket> socket)
                               -> std::shared_ptr<core::net::ITcpSocket> {
                    return std::make_shared<PolicedTcpSocket>(std::move(socket), family, _policy);
                });
        }

        [[nodiscard]] std::expected<std::shared_ptr<core::net::IAsyncDatagramSocket>, NetError> openUdp(
            AddressFamily family) override
        {
            return core::net::openAsyncDatagramSocket(*_loop, family)
                .transform([&](std::unique_ptr<core::net::IAsyncDatagramSocket> socket)
                               -> std::shared_ptr<core::net::IAsyncDatagramSocket> {
                    return std::make_shared<PolicedDatagramSocket>(std::move(socket), _policy);
                });
        }

      private:
        core::net::EventLoop* _loop;
        std::shared_ptr<NetworkPolicy const> _policy;
    };

} // namespace

std::unique_ptr<ISocketFactory> makePolicedSocketFactory(core::net::EventLoop& loop, NetworkPolicy policy)
{
    return std::make_unique<PolicedSocketFactory>(loop, std::move(policy));
}

} // namespace isoline::wasi::policy
