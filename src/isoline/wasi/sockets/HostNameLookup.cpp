// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/sockets/HostNameLookup.hpp>

#include <core/net/IpSocketAddress.hpp>

#include <algorithm>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/policy/NetworkPolicy.hpp>
#include <isoline/wasi/sockets/ErrorMapping.hpp>

namespace isoline::wasi::sockets
{

namespace
{
    namespace lookup = generated::sockets::ipNameLookup;
    namespace typed = component::api::typed;

    /// The WIT form of @p address.
    [[nodiscard]] lookup::IpAddress witAddressOf(policy::IpAddress const& address)
    {
        if (auto const* const v4 = std::get_if<core::net::Ipv4Address>(&address))
        {
            auto const& octets = v4->octets;
            return typed::Case<"ipv4", generated::sockets::types::Ipv4Address> {
                { octets[0], octets[1], octets[2], octets[3] }
            };
        }
        auto const& segments = std::get<core::net::Ipv6Address>(address).segments;
        return typed::Case<"ipv6", generated::sockets::types::Ipv6Address> { { segments[0],
                                                                               segments[1],
                                                                               segments[2],
                                                                               segments[3],
                                                                               segments[4],
                                                                               segments[5],
                                                                               segments[6],
                                                                               segments[7] } };
    }

    /// The IP address @p name is a literal of: plain, or an IPv6 one in brackets.
    [[nodiscard]] std::optional<policy::IpAddress> literalOf(std::string_view name) noexcept
    {
        if (name.size() > 2 && name.starts_with('[') && name.ends_with(']'))
        {
            auto const inner = policy::parseIpAddress(name.substr(1, name.size() - 2));
            if (inner && std::holds_alternative<core::net::Ipv6Address>(*inner))
                return inner;
            return std::nullopt;
        }
        return policy::parseIpAddress(name);
    }

    /// One lookup's place among its context's pending ones, given back when destroyed.
    class PendingPlace
    {
      public:
        PendingPlace(std::shared_ptr<PendingLookups> pending, WasiContext const* context) noexcept:
            _pending { std::move(pending) }, _context { context }
        {
        }
        PendingPlace(PendingPlace const&) = delete;
        PendingPlace& operator=(PendingPlace const&) = delete;
        PendingPlace(PendingPlace&&) = delete;
        PendingPlace& operator=(PendingPlace&&) = delete;
        ~PendingPlace() { _pending->leave(_context); }

      private:
        std::shared_ptr<PendingLookups> _pending;
        WasiContext const* _context;
    };

    /// @p answer without IPv4-mapped addresses (D2) and without repeats, in order, in WIT form.
    [[nodiscard]] std::vector<lookup::IpAddress> addressesOf(
        std::vector<core::net::ResolvedEndpoint> const& answer)
    {
        auto addresses = std::vector<lookup::IpAddress> {};
        for (auto const& endpoint: answer)
        {
            auto const address = core::net::toIpSocketAddress(endpoint);
            if (!address || policy::isIpv4Mapped(*address))
                continue;
            auto wit = witAddressOf(address->address);
            if (std::ranges::find(addresses, wit) == addresses.end())
                addresses.push_back(std::move(wit));
        }
        return addresses;
    }
} // namespace

bool PendingLookups::enter(WasiContext const* context, uint32_t limit)
{
    auto const guard = std::scoped_lock { _mutex };
    auto& count = _pending[context];
    if (count >= limit)
    {
        if (count == 0)
            _pending.erase(context);
        return false;
    }
    ++count;
    return true;
}

void PendingLookups::leave(WasiContext const* context) noexcept
{
    auto const guard = std::scoped_lock { _mutex };
    auto const found = _pending.find(context);
    if (found == _pending.end())
        return;
    if (--found->second == 0)
        _pending.erase(found);
}

HostNameLookup::HostNameLookup(WasiServices const& services, WasiLimits const& limits):
    _resolver { &services.resolver },
    _loop { &services.loop },
    _maxPendingLookups { limits.maxPendingLookups },
    _pending { std::make_shared<PendingLookups>() }
{
}

core::async::Task<typed::HostResult<LookupAnswer>> HostNameLookup::resolveAddresses(typed::HostCall call,
                                                                                    std::string name)
{
    // A literal is answered as it is: no lookup, and no policy (WIT).
    if (auto const literal = literalOf(name))
        co_return LookupAnswer { std::vector { witAddressOf(*literal) } };

    auto ascii = policy::toAsciiLookupName(name);
    if (!ascii)
        co_return LookupAnswer { std::unexpected {
            lookupErrorCodeOf(LookupError::InvalidArgument, std::nullopt) } };

    // The context is read at the call's start, while the call is valid.
    auto const* const context = &call.state<WasiContext>();
    if (!_pending->enter(context, _maxPendingLookups))
        co_return LookupAnswer { std::unexpected {
            lookupErrorCodeOf(LookupError::Other, "too many lookups") } };
    auto const place = PendingPlace { _pending, context };

    auto const answer = co_await _resolver->resolve(std::move(*ascii), 0, _loop);
    if (!answer)
        co_return LookupAnswer { std::unexpected { lookupErrorOf(answer.error()) } };
    auto addresses = addressesOf(*answer);
    if (addresses.empty())
        co_return LookupAnswer { std::unexpected {
            lookupErrorCodeOf(LookupError::NameUnresolvable, std::nullopt) } };
    co_return LookupAnswer { std::move(addresses) };
}

} // namespace isoline::wasi::sockets
