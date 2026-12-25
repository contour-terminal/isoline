// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/net/EventLoop.hpp>
#include <core/net/IAsyncAddressResolver.hpp>
#include <core/net/IConnector.hpp>
#include <core/net/ITlsContext.hpp>

#include <memory>

#include <isoline/wasi/http/WasiHttp.hpp>
#include <isoline/wasi/policy/NetworkPolicy.hpp>

namespace isoline::wasi::http
{

/// The network of a component's wasi:http (P14b D3, D7): the system's connector dialing literal addresses
/// only, behind the policed connector, which resolves through the WASI host's policed resolver and checks
/// every address against the policy; and the client TLS context. One per WasiHost: the composition point of
/// the http network, as NativeWasiServices is of the WASI host's (the network lint exempts it for both).
class ComponentNetwork
{
  public:
    /// @param loop Where every connection runs; outlives it.
    /// @param resolver The WASI host's policed resolver (WasiServices::resolver); outlives it.
    /// @param policy The WASI host's network policy.
    /// @param tls The client TLS context; null: `https` is configuration-error.
    ComponentNetwork(core::net::EventLoop& loop,
                     core::net::IAsyncAddressResolver& resolver,
                     policy::NetworkPolicy policy,
                     std::shared_ptr<core::net::ITlsContext> tls);

    ComponentNetwork(ComponentNetwork const&) = delete;
    ComponentNetwork& operator=(ComponentNetwork const&) = delete;
    ComponentNetwork(ComponentNetwork&&) = delete;
    ComponentNetwork& operator=(ComponentNetwork&&) = delete;
    ~ComponentNetwork() = default;

    /// The wasi:http services over this network; valid while it lives.
    [[nodiscard]] WasiHttpServices services() noexcept;

  private:
    core::net::InlineAddressResolver _literals {};
    std::unique_ptr<core::net::IConnector> _system;
    std::unique_ptr<core::net::IConnector> _policed;
    std::shared_ptr<core::net::ITlsContext> _tls;
};

} // namespace isoline::wasi::http
