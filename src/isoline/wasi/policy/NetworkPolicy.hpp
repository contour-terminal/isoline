// SPDX-License-Identifier: Apache-2.0
#pragma once
// The network allow-list (P14b D2): rows, default deny, one policy per WasiHost. Connect, bind and listen are
// checked on the resolved address at the moment of the operation, never on a name (DNS rebinding stays
// closed); name lookups are checked against lookup rules over ASCII names.

#include <core/net/IpSocketAddress.hpp>
#include <core/text/DomainName.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace isoline::wasi::policy
{

/// What a network rule admits.
enum class NetworkOperation : uint8_t
{
    Connect, ///< A TCP connect, a UDP connect, a UDP send to an explicit remote, an HTTP dial.
    Bind,    ///< A bind, the implicit one of an unbound listen included.
    Listen,  ///< A listen, checked on the address the socket is bound to.
};

/// An address prefix: every address whose first @c prefixLength bits are @c network's.
struct AddressPattern
{
    /// The network, its port unused; none for any address of either family (`*`).
    std::optional<core::net::IpSocketAddress> network;
    uint8_t prefixLength = 0; ///< How many leading bits must match: 0–32 for IPv4, 0–128 for IPv6.
};

/// The ports @c first to @c last, both included.
struct PortRange
{
    uint16_t first = 0;     ///< The lowest port admitted.
    uint16_t last = 65'535; ///< The highest port admitted.
};

/// One row of the allow-list: an operation on the addresses and ports it admits. Every field defaults to its
/// widest value, so a rule is built by parseNetworkRule() or with every field named.
struct NetworkRule
{
    NetworkOperation operation = NetworkOperation::Connect; ///< The operation the row admits.
    AddressPattern address;                                 ///< The addresses it admits.
    PortRange ports;                                        ///< The ports it admits.
};

/// One lookup rule: an exact name (`example.com`), every name below a suffix (`*.example.com`, not the suffix
/// itself), or every name (`*`). Stored ASCII and lowercase (parseLookupRule()); a rule of any other spelling
/// admits nothing.
struct LookupRule
{
    std::string name; ///< The pattern.
};

/// An IP address without a port: the family is the alternative held.
using IpAddress = std::variant<core::net::Ipv4Address, core::net::Ipv6Address>;

/// The network allow-list of one WasiHost (D2): fixed when the factories, resolver and connector are built
/// over it, so that no store reaches the network under another store's policy.
class NetworkPolicy
{
  public:
    /// @param rules The connect, bind and listen rows; an operation no row admits is denied.
    /// @param lookups The lookup rules; a name no rule admits is denied.
    NetworkPolicy(std::vector<NetworkRule> rules, std::vector<LookupRule> lookups);

    /// @return The policy that admits nothing: the default.
    [[nodiscard]] static NetworkPolicy denyAll();

    /// @return The policy that admits every operation on every address and port, and every lookup
    ///         (`--inherit-network`).
    [[nodiscard]] static NetworkPolicy allowAll();

    /// Whether a row admits @p operation on @p address. A bool, because it asks. A wildcard or port-0 address
    /// is checked as written. An IPv4-mapped IPv6 address is checked as its IPv4 address, which only HTTP
    /// literals and the connector reach: wasi:sockets refuses one as invalid-argument before asking (D2).
    /// @param operation The operation.
    /// @param address The address it is performed on.
    /// @return Whether some row admits it.
    [[nodiscard]] bool permits(NetworkOperation operation,
                               core::net::IpSocketAddress const& address) const noexcept;

    /// Whether a lookup rule admits @p asciiName, compared without regard to ASCII case and to one trailing
    /// dot.
    /// @param asciiName The name, already ASCII (toAsciiLookupName()).
    /// @return Whether some lookup rule admits it.
    [[nodiscard]] bool permitsLookup(std::string_view asciiName) const noexcept;

  private:
    std::vector<NetworkRule> _rules;
    std::vector<LookupRule> _lookups;
};

/// Parses one rule of a `--allow-connect`, `--allow-bind` or `--allow-listen` flag (D10):
/// `ADDRESS[/PREFIX]:PORT[-PORT]`, where ADDRESS is a dotted IPv4 address, a bracketed IPv6 one (`[::1]`, its
/// prefix after the bracket: `[2001:db8::]/32`) or `*`, and a port is a number or `*`.
/// @param operation The operation the rule admits.
/// @param text The rule, as written: `10.0.0.0/8:80-443`, `[::1]:8080`, `*:*`.
/// @return The rule; or what is wrong with @p text.
[[nodiscard]] std::expected<NetworkRule, std::string> parseNetworkRule(NetworkOperation operation,
                                                                       std::string_view text);

/// The ASCII form of a host name under core-cpp's `wasi` IDNA profile (D1): UTS #46 ToASCII, Nontransitional,
/// so lowercase and every Unicode label Punycode (`bücher` is `xn--bcher-kva`); every label 1–63 bytes, at
/// most 253 bytes without one trailing dot, no forbidden domain code point. Non-strict as WHATWG's URL
/// standard: no STD3 rules and no hyphen checks, so `_dmarc.example` and `r3---sn-abc.example` pass.
/// @param name The name, in UTF-8, as the guest or the command line gave it.
/// @return The ASCII name; or the first reason there is none.
[[nodiscard]] std::expected<std::string, core::text::DomainNameError> toAsciiLookupName(
    std::string_view name);

/// Parses one rule of `--allow-lookup` (D10): a name, `*.SUFFIX` or `*`, the name and the suffix made ASCII
/// by toAsciiLookupName().
/// @param text The rule, as written.
/// @return The rule, ASCII and lowercase; or what is wrong with @p text.
[[nodiscard]] std::expected<LookupRule, std::string> parseLookupRule(std::string_view text);

/// Whether @p address is an IPv4-mapped IPv6 address (`::ffff:a.b.c.d`, RFC 4291 §2.5.5.2): what wasi:sockets
/// refuses at bind, connect and send as invalid-argument, and a lookup never returns (D2).
/// @param address The address.
/// @return Whether it is one.
[[nodiscard]] bool isIpv4Mapped(core::net::IpSocketAddress const& address) noexcept;

/// Whether @p address is all zeros (`0.0.0.0`, `::`), an IPv4-mapped one as its IPv4 address: no host's.
/// @param address The address.
/// @return Whether it is.
[[nodiscard]] bool isUnspecifiedAddress(core::net::IpSocketAddress const& address) noexcept;

/// Whether @p address is a multicast one or the IPv4 limited broadcast, an IPv4-mapped one as its IPv4
/// address: no single host's.
/// @param address The address.
/// @return Whether it is.
[[nodiscard]] bool isNotUnicastAddress(core::net::IpSocketAddress const& address) noexcept;

/// Parses an IP address literal: dotted-decimal IPv4 (four decimal octets), or IPv6 in RFC 4291 text (`::`
/// once, an IPv4 tail), without brackets and without a zone.
/// @param text The literal.
/// @return The address; or none when @p text is not one.
[[nodiscard]] std::optional<IpAddress> parseIpAddress(std::string_view text) noexcept;

} // namespace isoline::wasi::policy
