// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/sockets/Addresses.hpp>

#include <algorithm>
#include <utility>
#include <variant>

#include <isoline/wasi/policy/NetworkPolicy.hpp>

namespace isoline::wasi::sockets
{

namespace
{
    namespace types = generated::sockets::types;
    namespace typed = component::api::typed;
    using core::net::AddressFamily;
    using core::net::IpSocketAddress;

    /// Whether @p address is all zeros (`0.0.0.0`, `::`).
    [[nodiscard]] bool isUnspecified(IpSocketAddress const& address) noexcept
    {
        if (auto const* const v4 = std::get_if<core::net::Ipv4Address>(&address.address))
            return std::ranges::all_of(v4->octets, [](uint8_t octet) { return octet == 0; });
        auto const& v6 = std::get<core::net::Ipv6Address>(address.address);
        return std::ranges::all_of(v6.segments, [](uint16_t segment) { return segment == 0; });
    }

    /// Whether @p address is a multicast one, or the IPv4 limited broadcast.
    [[nodiscard]] bool isNotUnicast(IpSocketAddress const& address) noexcept
    {
        if (auto const* const v4 = std::get_if<core::net::Ipv4Address>(&address.address))
            return (v4->octets[0] & 0xF0U) == 0xE0U
                   || std::ranges::all_of(v4->octets, [](uint8_t octet) { return octet == 0xFF; });
        return (std::get<core::net::Ipv6Address>(address.address).segments[0] & 0xFF00U) == 0xFF00U;
    }

    /// Whether @p address breaks @p rule for a socket of @p family.
    [[nodiscard]] bool breaks(AddressRule rule, AddressFamily family, IpSocketAddress const& address) noexcept
    {
        switch (rule)
        {
            case AddressRule::WrongFamily: return address.family() != family;
            case AddressRule::Ipv4Mapped: return policy::isIpv4Mapped(address);
            case AddressRule::NotUnicast: return isNotUnicast(address);
            case AddressRule::Unspecified: return isUnspecified(address);
            case AddressRule::PortZero: return address.port == 0;
        }
        return false;
    }
} // namespace

AddressFamily familyOf(types::IpAddressFamily family) noexcept
{
    return family == types::IpAddressFamily::Ipv6 ? AddressFamily::Ipv6 : AddressFamily::Ipv4;
}

types::IpAddressFamily witFamilyOf(AddressFamily family) noexcept
{
    return family == AddressFamily::Ipv6 ? types::IpAddressFamily::Ipv6 : types::IpAddressFamily::Ipv4;
}

IpSocketAddress addressOf(types::IpSocketAddress const& address)
{
    if (auto const* const v4 = std::get_if<typed::Case<"ipv4", types::Ipv4SocketAddress>>(&address))
    {
        auto const& [a, b, c, d] = v4->value.address;
        return IpSocketAddress { .address = core::net::Ipv4Address { .octets = { a, b, c, d } },
                                 .port = v4->value.port };
    }
    auto const& v6 = std::get<typed::Case<"ipv6", types::Ipv6SocketAddress>>(address).value;
    auto segments = std::array<uint16_t, 8> {};
    std::apply([&segments](auto... values) { segments = { values... }; }, v6.address);
    return IpSocketAddress { .address = core::net::Ipv6Address { .segments = segments },
                             .port = v6.port,
                             .flowInfo = v6.flowInfo,
                             .scopeId = v6.scopeId };
}

types::IpSocketAddress witAddressOf(IpSocketAddress const& address)
{
    if (auto const* const v4 = std::get_if<core::net::Ipv4Address>(&address.address))
    {
        auto const& octets = v4->octets;
        return typed::Case<"ipv4", types::Ipv4SocketAddress> { types::Ipv4SocketAddress {
            .port = address.port, .address = { octets[0], octets[1], octets[2], octets[3] } } };
    }
    auto const& s = std::get<core::net::Ipv6Address>(address.address).segments;
    return typed::Case<"ipv6", types::Ipv6SocketAddress> { types::Ipv6SocketAddress {
        .port = address.port,
        .flowInfo = address.flowInfo,
        .address = { s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7] },
        .scopeId = address.scopeId } };
}

std::expected<types::IpSocketAddress, types::ErrorCode> witEndpointOf(
    std::expected<core::net::ResolvedEndpoint, core::net::NetError> const& endpoint)
{
    if (!endpoint)
        return std::unexpected { socketErrorCodeOf(endpoint.error()) };
    auto const address = core::net::toIpSocketAddress(*endpoint);
    if (!address)
        return std::unexpected { socketErrorCodeOf(SocketError::InvalidState) };
    return witAddressOf(*address);
}

std::expected<void, AddressRule> checkAddress(AddressUse use,
                                              AddressFamily family,
                                              IpSocketAddress const& address) noexcept
{
    for (auto const& row: AddressCheckRows)
        if ((row.uses & std::to_underlying(use)) != 0 && breaks(row.rule, family, address))
            return std::unexpected { row.rule };
    return {};
}

} // namespace isoline::wasi::sockets
