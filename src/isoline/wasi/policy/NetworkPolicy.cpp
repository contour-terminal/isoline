// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/policy/NetworkPolicy.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <format>
#include <ranges>
#include <span>
#include <system_error>
#include <type_traits>
#include <utility>

namespace isoline::wasi::policy
{

namespace
{
    using core::net::IpSocketAddress;
    using core::net::Ipv4Address;
    using core::net::Ipv6Address;

    /// The longest host name, without a trailing dot (RFC 1035 §2.3.4, the `wasi` profile's length check).
    constexpr auto MaxNameBytes = std::size_t { 253 };
    /// The longest label.
    constexpr auto MaxLabelBytes = std::size_t { 63 };

    /// The ASCII characters a host name may not hold: WHATWG's forbidden host code points, the controls and
    /// space included (C0 controls and DEL are refused by range).
    constexpr auto ForbiddenHostCharacters = std::string_view { " #%/:<>?@[\\]^|" };

    /// The bits of @p address, most significant first, as bytes.
    template <typename Address>
    [[nodiscard]] constexpr auto bytesOf(Address const& address) noexcept
    {
        if constexpr (std::is_same_v<Address, Ipv4Address>)
            return address.octets;
        else
        {
            auto bytes = std::array<uint8_t, 16> {};
            for (auto const index: std::views::iota(std::size_t { 0 }, address.segments.size()))
            {
                bytes[index * 2] = static_cast<uint8_t>(address.segments[index] >> 8U);
                bytes[(index * 2) + 1] = static_cast<uint8_t>(address.segments[index] & 0xffU);
            }
            return bytes;
        }
    }

    /// Whether the first @p bits bits of @p left and @p right agree.
    template <std::size_t Size>
    [[nodiscard]] constexpr bool samePrefix(std::array<uint8_t, Size> const& left,
                                            std::array<uint8_t, Size> const& right,
                                            std::size_t bits) noexcept
    {
        auto const whole = std::min(bits / 8, Size);
        if (!std::ranges::equal(std::span { left }.first(whole), std::span { right }.first(whole)))
            return false;
        auto const rest = bits % 8;
        if (rest == 0 || whole == Size)
            return true;
        auto const mask = static_cast<uint8_t>(0xffU << (8 - rest));
        return (left[whole] & mask) == (right[whole] & mask);
    }

    /// @p address with an IPv4-mapped IPv6 address (`::ffff:a.b.c.d`) replaced by its IPv4 address (D2).
    [[nodiscard]] IpAddress unmapped(IpAddress const& address) noexcept
    {
        auto const* const v6 = std::get_if<Ipv6Address>(&address);
        if (v6 == nullptr)
            return address;
        auto const& segments = v6->segments;
        constexpr auto MappedPrefix = std::array<uint16_t, 6> { 0, 0, 0, 0, 0, 0xffff };
        if (!std::ranges::equal(std::span { segments }.first(6), MappedPrefix))
            return address;
        return Ipv4Address { .octets = { static_cast<uint8_t>(segments[6] >> 8U),
                                         static_cast<uint8_t>(segments[6] & 0xffU),
                                         static_cast<uint8_t>(segments[7] >> 8U),
                                         static_cast<uint8_t>(segments[7] & 0xffU) } };
    }

    /// Whether @p pattern admits @p address (already unmapped).
    [[nodiscard]] bool matches(AddressPattern const& pattern, IpAddress const& address) noexcept
    {
        if (!pattern.network)
            return true;
        auto const network = unmapped(pattern.network->address);
        if (network.index() != address.index())
            return false;
        return std::visit(
            [&](auto const& candidate) {
                using Address = std::decay_t<decltype(candidate)>;
                return samePrefix(
                    bytesOf(std::get<Address>(network)), bytesOf(candidate), pattern.prefixLength);
            },
            address);
    }

    /// @p text without one trailing dot.
    [[nodiscard]] constexpr std::string_view withoutTrailingDot(std::string_view text) noexcept
    {
        return text.ends_with('.') ? text.substr(0, text.size() - 1) : text;
    }

    /// Whether @p left and @p right are equal without regard to ASCII case.
    [[nodiscard]] constexpr bool equalIgnoringCase(std::string_view left, std::string_view right) noexcept
    {
        auto const lower = [](char character) {
            return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a')
                                                        : character;
        };
        return std::ranges::equal(left, right, {}, lower, lower);
    }

    /// Whether @p rule admits @p name (without a trailing dot).
    [[nodiscard]] bool admits(LookupRule const& rule, std::string_view name) noexcept
    {
        auto const pattern = std::string_view { rule.name };
        if (pattern == "*")
            return true;
        if (pattern.starts_with("*."))
        {
            auto const suffix = pattern.substr(1); // ".example.com"
            return name.size() > suffix.size()
                   && equalIgnoringCase(name.substr(name.size() - suffix.size()), suffix);
        }
        return equalIgnoringCase(withoutTrailingDot(pattern), name);
    }

    /// Parses a decimal number of at most @p maximum, every character a digit.
    template <typename Number>
    [[nodiscard]] std::optional<Number> parseDecimal(std::string_view text, Number maximum) noexcept
    {
        if (text.empty() || text.size() > 5
            || !std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; }))
            return std::nullopt;
        auto value = uint32_t { 0 };
        auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (error != std::errc {} || end != text.data() + text.size() || value > maximum)
            return std::nullopt;
        return static_cast<Number>(value);
    }

    /// Parses dotted-decimal IPv4: four octets of at most three digits.
    [[nodiscard]] std::optional<Ipv4Address> parseIpv4(std::string_view text) noexcept
    {
        auto address = Ipv4Address {};
        auto count = std::size_t { 0 };
        for (auto const part: std::views::split(text, '.'))
        {
            if (count == address.octets.size())
                return std::nullopt;
            auto const piece = std::string_view { part.begin(), part.end() };
            if (piece.size() > 3)
                return std::nullopt;
            auto const octet = parseDecimal<uint8_t>(piece, uint8_t { 255 });
            if (!octet)
                return std::nullopt;
            address.octets[count++] = *octet;
        }
        if (count != address.octets.size())
            return std::nullopt;
        return address;
    }

    /// Parses one IPv6 segment: one to four hexadecimal digits.
    [[nodiscard]] std::optional<uint16_t> parseSegment(std::string_view text) noexcept
    {
        if (text.empty() || text.size() > 4)
            return std::nullopt;
        auto value = uint16_t { 0 };
        auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, 16);
        if (error != std::errc {} || end != text.data() + text.size())
            return std::nullopt;
        return value;
    }

    /// Up to eight IPv6 segments, as parsed.
    struct SegmentRun
    {
        std::array<uint16_t, 8> segments {}; ///< The segments, the first @c count of them parsed.
        std::size_t count = 0;               ///< How many were parsed.
    };

    /// Parses a run of colon-separated segments, the last of which may be an IPv4 tail when @p tailAllowed.
    /// @return The run; none when malformed or longer than @p limit.
    [[nodiscard]] std::optional<SegmentRun> parseSegments(std::string_view text,
                                                          std::size_t limit,
                                                          bool tailAllowed) noexcept
    {
        auto run = SegmentRun {};
        if (text.empty())
            return run;
        auto const push = [&run, limit](uint16_t segment) {
            if (run.count == limit)
                return false;
            run.segments[run.count++] = segment;
            return true;
        };
        for (auto const part: std::views::split(text, ':'))
        {
            auto const piece = std::string_view { part.begin(), part.end() };
            auto const isLast = piece.data() + piece.size() == text.data() + text.size();
            if (isLast && tailAllowed && piece.contains('.'))
            {
                auto const tail = parseIpv4(piece);
                if (!tail || !push(static_cast<uint16_t>((tail->octets[0] << 8U) | tail->octets[1]))
                    || !push(static_cast<uint16_t>((tail->octets[2] << 8U) | tail->octets[3])))
                    return std::nullopt;
                continue;
            }
            auto const segment = parseSegment(piece);
            if (!segment || !push(*segment))
                return std::nullopt;
        }
        return run;
    }

    /// Parses IPv6 text (RFC 4291 §2.2): eight segments, or fewer around one `::`, the last two possibly an
    /// IPv4 tail.
    [[nodiscard]] std::optional<Ipv6Address> parseIpv6(std::string_view text) noexcept
    {
        constexpr auto Segments = std::size_t { 8 };
        auto address = Ipv6Address {};
        auto const gap = text.find("::");
        if (gap == std::string_view::npos)
        {
            auto const all = parseSegments(text, Segments, true);
            if (!all || all->count != Segments)
                return std::nullopt;
            address.segments = all->segments;
            return address;
        }
        auto const tailText = text.substr(gap + 2);
        if (tailText.contains("::"))
            return std::nullopt;
        auto const head = parseSegments(text.substr(0, gap), Segments - 1, false);
        auto const tail = parseSegments(tailText, Segments - 1, true);
        if (!head || !tail || head->count + tail->count > Segments - 1)
            return std::nullopt;
        std::ranges::copy(std::span { head->segments }.first(head->count), address.segments.begin());
        std::ranges::copy(std::span { tail->segments }.first(tail->count),
                          address.segments.end() - static_cast<std::ptrdiff_t>(tail->count));
        return address;
    }

    /// Parses the address part of a rule: `*`, `a.b.c.d[/n]` or `[v6][/n]`.
    [[nodiscard]] std::expected<AddressPattern, std::string> parseAddressPattern(std::string_view text)
    {
        if (text == "*")
            return AddressPattern {};
        auto host = text;
        auto prefixText = std::optional<std::string_view> {};
        auto const isBracketed = text.starts_with('[');
        if (isBracketed)
        {
            auto const close = text.find(']');
            if (close == std::string_view::npos)
                return std::unexpected { std::format("'{}': an IPv6 address lacks its closing bracket",
                                                     text) };
            host = text.substr(1, close - 1);
            auto const after = text.substr(close + 1);
            if (!after.empty())
            {
                if (!after.starts_with('/'))
                    return std::unexpected { std::format("'{}': unexpected text after the IPv6 address",
                                                         text) };
                prefixText = after.substr(1);
            }
        }
        else if (auto const slash = text.find('/'); slash != std::string_view::npos)
        {
            host = text.substr(0, slash);
            prefixText = text.substr(slash + 1);
        }

        auto address = std::optional<IpAddress> {};
        if (isBracketed)
        {
            if (auto const v6 = parseIpv6(host))
                address = *v6;
        }
        else if (auto const v4 = parseIpv4(host))
            address = *v4;
        if (!address)
            return std::unexpected { std::format(
                "'{}' is neither '*', a dotted IPv4 address nor a bracketed IPv6 address", host) };

        auto const bits = static_cast<uint8_t>(std::holds_alternative<Ipv4Address>(*address) ? 32 : 128);
        auto prefixLength = bits;
        if (prefixText)
        {
            auto const parsed = parseDecimal<uint8_t>(*prefixText, bits);
            if (!parsed)
                return std::unexpected { std::format("'{}': the prefix length is not 0–{}", text, bits) };
            prefixLength = *parsed;
        }
        return AddressPattern { .network = IpSocketAddress { .address = *address },
                                .prefixLength = prefixLength };
    }

    /// Parses the port part of a rule: `*`, `N` or `N-M`.
    [[nodiscard]] std::expected<PortRange, std::string> parsePortRange(std::string_view text)
    {
        if (text == "*")
            return PortRange {};
        auto const dash = text.find('-');
        auto const first = parseDecimal<uint16_t>(text.substr(0, dash), 65'535);
        auto const last =
            dash == std::string_view::npos ? first : parseDecimal<uint16_t>(text.substr(dash + 1), 65'535);
        if (!first || !last)
            return std::unexpected { std::format("'{}' is not a port 0–65535, a range of them, or '*'",
                                                 text) };
        if (*first > *last)
            return std::unexpected { std::format("'{}': the range ends before it begins", text) };
        return PortRange { .first = *first, .last = *last };
    }

    /// Whether @p character may stand in a host name's label.
    [[nodiscard]] constexpr bool isHostCharacter(char character) noexcept
    {
        auto const code = static_cast<unsigned char>(character);
        return code > 0x20 && code < 0x7f && !ForbiddenHostCharacters.contains(character);
    }

} // namespace

NetworkPolicy::NetworkPolicy(std::vector<NetworkRule> rules, std::vector<LookupRule> lookups):
    _rules { std::move(rules) }, _lookups { std::move(lookups) }
{
}

NetworkPolicy NetworkPolicy::denyAll()
{
    return NetworkPolicy { {}, {} };
}

NetworkPolicy NetworkPolicy::allowAll()
{
    auto rules = std::vector<NetworkRule> {};
    for (auto const operation:
         { NetworkOperation::Connect, NetworkOperation::Bind, NetworkOperation::Listen })
        rules.push_back(NetworkRule { .operation = operation, .address = {}, .ports = {} });
    return NetworkPolicy { std::move(rules), { LookupRule { .name = "*" } } };
}

bool NetworkPolicy::permits(NetworkOperation operation, IpSocketAddress const& address) const noexcept
{
    auto const host = unmapped(address.address);
    return std::ranges::any_of(_rules, [&](NetworkRule const& rule) {
        return rule.operation == operation && address.port >= rule.ports.first
               && address.port <= rule.ports.last && matches(rule.address, host);
    });
}

bool NetworkPolicy::permitsLookup(std::string_view asciiName) const noexcept
{
    auto const name = withoutTrailingDot(asciiName);
    if (name.empty())
        return false;
    return std::ranges::any_of(_lookups, [name](LookupRule const& rule) { return admits(rule, name); });
}

std::expected<NetworkRule, std::string> parseNetworkRule(NetworkOperation operation, std::string_view text)
{
    // The port follows the last colon: an IPv6 address is bracketed, so its colons come before it.
    auto const colon = text.rfind(':');
    if (colon == std::string_view::npos || (!text.starts_with('[') && text.substr(0, colon).contains(':')))
        return std::unexpected { std::format("'{}' is not ADDRESS[/PREFIX]:PORT[-PORT]", text) };
    if (text.starts_with('[') && !text.substr(0, colon).contains(']'))
        return std::unexpected { std::format("'{}' is not [IPV6][/PREFIX]:PORT[-PORT]", text) };
    return parseAddressPattern(text.substr(0, colon)).and_then([&](AddressPattern address) {
        return parsePortRange(text.substr(colon + 1)).transform([&](PortRange ports) {
            return NetworkRule { .operation = operation, .address = address, .ports = ports };
        });
    });
}

std::expected<std::string, DomainNameFailure> toAsciiLookupName(std::string_view name)
{
    // TODO(P14b Task 4): convert through core::text::toAsciiDomainName(name, domainNameProfile("wasi")) once
    // core-cpp's IDNA (Task 2) is re-vendored; until then a name beyond ASCII has no ASCII form here.
    if (std::ranges::any_of(name,
                            [](char character) { return static_cast<unsigned char>(character) >= 0x80; }))
        return std::unexpected { DomainNameFailure::UnicodeUnsupported };

    auto const bare = withoutTrailingDot(name);
    if (bare.empty() || bare.size() > MaxNameBytes)
        return std::unexpected { DomainNameFailure::Malformed };
    for (auto const label: std::views::split(bare, '.'))
    {
        auto const size = static_cast<std::size_t>(std::ranges::distance(label));
        if (size == 0 || size > MaxLabelBytes || !std::ranges::all_of(label, isHostCharacter))
            return std::unexpected { DomainNameFailure::Malformed };
    }
    auto ascii = std::string { name };
    for (auto& character: ascii)
        if (character >= 'A' && character <= 'Z')
            character = static_cast<char>(character - 'A' + 'a');
    return ascii;
}

std::expected<LookupRule, std::string> parseLookupRule(std::string_view text)
{
    if (text == "*")
        return LookupRule { .name = "*" };
    auto const isSuffix = text.starts_with("*.");
    auto const name = isSuffix ? text.substr(2) : text;
    // A wildcard stands only as the whole rule or as its first label.
    if (name.contains('*'))
        return std::unexpected { std::format("'{}': '*' stands alone or as the first label only", text) };
    auto ascii = toAsciiLookupName(name);
    if (!ascii)
        return std::unexpected { ascii.error() == DomainNameFailure::UnicodeUnsupported
                                     ? std::format("'{}': names beyond ASCII wait for IDNA", text)
                                     : std::format("'{}' is not a host name, '*.SUFFIX' or '*'", text) };
    return LookupRule { .name = isSuffix ? "*." + *ascii : std::move(*ascii) };
}

bool isIpv4Mapped(IpSocketAddress const& address) noexcept
{
    return std::holds_alternative<Ipv6Address>(address.address)
           && std::holds_alternative<Ipv4Address>(unmapped(address.address));
}

std::optional<IpAddress> parseIpAddress(std::string_view text) noexcept
{
    if (auto const v4 = parseIpv4(text))
        return *v4;
    if (auto const v6 = parseIpv6(text))
        return *v6;
    return std::nullopt;
}

} // namespace isoline::wasi::policy
