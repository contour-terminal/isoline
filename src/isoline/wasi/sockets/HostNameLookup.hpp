// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:sockets/ip-name-lookup (P14b Task 6): resolve-addresses over the WasiHost's policed resolver
// (WasiServices::resolver, D3).

#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/IAsyncAddressResolver.hpp>

#include <cstdint>
#include <memory>
#include <string>

#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/WasiServices.hpp>
#include <isoline/wasi/generated/sockets/ipNameLookup.hpp>
#include <isoline/wasi/sockets/ContextQuota.hpp>

namespace isoline::wasi::sockets
{

/// What resolve-addresses answers.
using LookupAnswer = std::expected<std::vector<generated::sockets::ipNameLookup::IpAddress>,
                                   generated::sockets::ipNameLookup::ErrorCode>;

/// The lookups of each context not yet answered (one WasiHost's, shared with each lookup in flight).
using PendingLookups = ContextQuota;

/// `wasi:sockets/ip-name-lookup` (Task 6). resolve-addresses answers an IP literal as it is, without a lookup
/// and without the policy (WIT); a name is made ASCII by policy::toAsciiLookupName() (failure:
/// invalid-argument), and looked up through the policed resolver, which refuses a name the lookup rules deny
/// (access-denied). The answer is deduplicated in order and holds no IPv4-mapped address; an empty one is
/// name-unresolvable. A context holds at most WasiLimits::maxPendingLookups lookups at once; one more is
/// `other("too many lookups")`, because the WIT's error-code has no out-of-memory case. A cancelled subtask
/// stops its lookup (the resolver honours the flow's stop token).
class HostNameLookup final: public generated::sockets::ipNameLookup::IHost
{
  public:
    /// @param services The resolver and the loop; outlive the host.
    /// @param limits WasiLimits::maxPendingLookups.
    HostNameLookup(WasiServices const& services, WasiLimits const& limits);

    [[nodiscard]] core::async::Task<component::api::typed::HostResult<LookupAnswer>> resolveAddresses(
        component::api::typed::HostCall call, std::string name) override;

  private:
    core::net::IAsyncAddressResolver* _resolver;
    core::net::EventLoop* _loop;
    uint32_t _maxPendingLookups;
    std::shared_ptr<PendingLookups> _pending;
};

} // namespace isoline::wasi::sockets
