// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/http/ComponentNetwork.hpp>

#include <utility>

#include <isoline/wasi/policy/PolicedConnector.hpp>

namespace isoline::wasi::http
{

ComponentNetwork::ComponentNetwork(core::net::EventLoop& loop,
                                   core::net::IAsyncAddressResolver& resolver,
                                   policy::NetworkPolicy policy,
                                   std::shared_ptr<core::net::ITlsContext> tls):
    _system { core::net::makeConnector(loop, _literals) },
    _policed { policy::makePolicedConnector(*_system, resolver, loop, std::move(policy)) },
    _tls { std::move(tls) }
{
}

WasiHttpServices ComponentNetwork::services() noexcept
{
    return WasiHttpServices { .connector = *_policed, .tls = _tls.get() };
}

} // namespace isoline::wasi::http
