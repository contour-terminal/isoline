// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:sockets' socket options (P14b Tasks 8–9): each WIT option pair (`get-<stem>`, `set-<stem>`) is one row
// naming core-cpp's SocketOption and how the WIT's value converts to it. Durations are the WIT's nanoseconds
// and the kernel's whole seconds (core-cpp's OptionScale::Seconds): a setter rounds up, a getter multiplies.
// A setter given 0 is invalid-argument where the WIT says so; buffer sizes are clamped by core-cpp.

#include <core/net/NetError.hpp>
#include <core/net/SocketOption.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <limits>
#include <string_view>

#include <isoline/wasi/sockets/ErrorMapping.hpp>

namespace isoline::wasi::sockets
{

/// What the WIT's value of an option is.
enum class OptionUnit : uint8_t
{
    Count,       ///< A number, the same on both sides.
    Flag,        ///< A bool.
    Nanoseconds, ///< A WIT duration; the kernel's whole seconds.
};

/// Whether a setter takes 0.
enum class ZeroValue : uint8_t
{
    Allowed, ///< 0 is a value (false).
    Refused, ///< "If the provided value is 0, an invalid-argument error is returned." (WIT)
};

/// One option: its WIT stem, core-cpp's option, and how its value converts.
struct WitOptionRow
{
    std::string_view stem;                                          ///< `keep-alive-idle-time`.
    core::net::SocketOption option = core::net::SocketOption::Last; ///< core-cpp's option.
    OptionUnit unit = OptionUnit::Count;                            ///< The WIT value's unit.
    ZeroValue zero = ZeroValue::Refused;                            ///< Whether its setter takes 0.
};

/// tcp-socket's options: the WIT's seven pairs.
inline constexpr auto TcpOptionRows = std::to_array<WitOptionRow>({
    { .stem = "keep-alive-enabled",
      .option = core::net::SocketOption::KeepAliveEnabled,
      .unit = OptionUnit::Flag,
      .zero = ZeroValue::Allowed },
    { .stem = "keep-alive-idle-time",
      .option = core::net::SocketOption::KeepAliveIdleTime,
      .unit = OptionUnit::Nanoseconds },
    { .stem = "keep-alive-interval",
      .option = core::net::SocketOption::KeepAliveInterval,
      .unit = OptionUnit::Nanoseconds },
    { .stem = "keep-alive-count", .option = core::net::SocketOption::KeepAliveCount },
    { .stem = "hop-limit", .option = core::net::SocketOption::UnicastHopLimit },
    { .stem = "receive-buffer-size", .option = core::net::SocketOption::ReceiveBufferSize },
    { .stem = "send-buffer-size", .option = core::net::SocketOption::SendBufferSize },
});

/// udp-socket's options: the WIT's three pairs.
inline constexpr auto UdpOptionRows = std::to_array<WitOptionRow>({
    { .stem = "unicast-hop-limit", .option = core::net::SocketOption::UnicastHopLimit },
    { .stem = "receive-buffer-size", .option = core::net::SocketOption::ReceiveBufferSize },
    { .stem = "send-buffer-size", .option = core::net::SocketOption::SendBufferSize },
});

/// The row of @p stem in @p rows (checked at compile time where called with a literal).
template <std::size_t Count>
[[nodiscard]] constexpr WitOptionRow const& optionRow(std::array<WitOptionRow, Count> const& rows,
                                                      std::string_view stem) noexcept
{
    auto const row = std::ranges::find(rows, stem, &WitOptionRow::stem);
    return row == rows.end() ? rows.front() : *row;
}

/// One second in nanoseconds.
inline constexpr uint64_t NanosecondsPerSecond = 1'000'000'000;

/// The value core-cpp takes for the WIT's @p value of @p row.
/// @return It; or invalid-argument for a 0 the row refuses.
[[nodiscard]] constexpr std::expected<uint64_t, SocketError> wireValueOf(WitOptionRow const& row,
                                                                         uint64_t value) noexcept
{
    if (value == 0 && row.zero == ZeroValue::Refused)
        return std::unexpected { SocketError::InvalidArgument };
    switch (row.unit)
    {
        case OptionUnit::Count: return value;
        case OptionUnit::Flag: return value != 0 ? 1 : 0;
        case OptionUnit::Nanoseconds:
            return (value / NanosecondsPerSecond) + (value % NanosecondsPerSecond != 0 ? 1 : 0);
    }
    return value; // uncovered(exhaustive-switch)
}

/// The WIT's value of core-cpp's @p value of @p row.
[[nodiscard]] constexpr uint64_t witValueOf(WitOptionRow const& row, uint64_t value) noexcept
{
    if (row.unit == OptionUnit::Nanoseconds)
        return value > std::numeric_limits<uint64_t>::max() / NanosecondsPerSecond
                   ? std::numeric_limits<uint64_t>::max()
                   : value * NanosecondsPerSecond;
    return value;
}

/// Reads @p row's option of @p object (a socket, a listener) as the WIT's value.
/// @return It; or the error-code of the failure.
template <typename Object>
[[nodiscard]] std::expected<uint64_t, generated::sockets::types::ErrorCode> readOption(
    Object const& object, WitOptionRow const& row)
{
    auto const value = object.option(row.option);
    if (!value)
        return std::unexpected { socketErrorCodeOf(value.error()) }; // uncovered(socket-option-refused)
    return witValueOf(row, *value);
}

/// Sets @p row's option of @p object to the WIT's @p value.
/// @return Nothing; or the error-code of the failure.
template <typename Object>
[[nodiscard]] std::expected<void, generated::sockets::types::ErrorCode> writeOption(Object& object,
                                                                                    WitOptionRow const& row,
                                                                                    uint64_t value)
{
    auto const wire = wireValueOf(row, value);
    if (!wire)
        return std::unexpected { socketErrorCodeOf(wire.error()) };
    if (auto set = object.setOption(row.option, *wire); !set)
        return std::unexpected { socketErrorCodeOf(set.error()) }; // uncovered(socket-option-refused)
    return {};
}

} // namespace isoline::wasi::sockets
