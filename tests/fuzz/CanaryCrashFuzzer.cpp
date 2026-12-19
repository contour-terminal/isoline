// SPDX-License-Identifier: Apache-2.0
// isoline_canary_crash_fuzzer: a fuzz target for the campaign workflow's custody check alone, never
// campaigned (P15a Task 2; its row in targets.txt). An input that starts with the 16-byte marker CanaryMarker
// is a finding: it prints a report that holds the marker in hex and in Base64, as libFuzzer's own report
// holds a short input, and the component main aborts. Every fuzzer output of a campaign leaves its runner
// only sealed, so the custody check looks for the marker, in each of its spellings, in what GitHub stores of
// a run that fuzzed it. Every other input passes. Its mains are the component targets': a target there is a
// name and a function.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>

#include "ComponentFuzzTargets.hpp"

namespace
{

/// What a canary input starts with.
constexpr auto CanaryMarker = std::string_view { "ISOLINE-CANARY-1" };

/// @p bytes in lowercase hex, two digits each.
[[nodiscard]] std::string hexOf(std::span<std::byte const> bytes)
{
    auto text = std::string {};
    for (auto const byte: bytes)
        text += std::format("{:02x}", std::to_integer<unsigned>(byte));
    return text;
}

/// @p bytes in Base64 (RFC 4648, padded), as libFuzzer prints an input.
[[nodiscard]] std::string base64Of(std::span<std::byte const> bytes)
{
    constexpr auto Alphabet =
        std::string_view { "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/" };
    constexpr auto GroupBytes = std::size_t { 3 };
    constexpr auto ByteBits = std::size_t { 8 };
    constexpr auto SextetBits = std::size_t { 6 };
    constexpr auto SextetMask = uint32_t { 0x3F };
    auto text = std::string {};
    // Groups of three bytes, the last one shorter: no views::chunk or views::enumerate, which Apple's
    // libc++ lacks (AGENT.md, check-portable-ranges).
    auto const groups = (bytes.size() + GroupBytes - 1) / GroupBytes;
    for (auto const start: std::views::iota(std::size_t { 0 }, groups))
    {
        auto const offset = start * GroupBytes;
        auto const group = bytes.subspan(offset, std::min(GroupBytes, bytes.size() - offset));
        auto bits = uint32_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, group.size()))
            bits |= std::to_integer<uint32_t>(group[index]) << (ByteBits * (GroupBytes - 1 - index));
        for (auto const index: std::views::iota(std::size_t { 0 }, GroupBytes + 1))
            text += index <= group.size()
                        ? Alphabet[(bits >> (SextetBits * (GroupBytes - index))) & SextetMask]
                        : '=';
    }
    return text;
}

std::expected<void, std::string> runCanary(std::span<std::byte const> input)
{
    auto const marker = std::as_bytes(std::span { CanaryMarker });
    if (input.size() < marker.size() || !std::ranges::equal(input.first(marker.size()), marker))
        return {};
    return std::unexpected { std::format(
        "==isoline== ERROR: the canary crashed on its marker, hex {} Base64 {}",
        hexOf(marker),
        base64Of(marker)) };
}

} // namespace

isoline::fuzz::component::ComponentFuzzTarget const isoline::fuzz::component::thisTarget {
    .name = "isoline_canary_crash_fuzzer",
    .run = &runCanary,
};
