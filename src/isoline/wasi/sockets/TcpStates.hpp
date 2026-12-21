// SPDX-License-Identifier: Apache-2.0
#pragma once
// The TCP socket's state machine (P14b D4, Task 7). The WIT's tcp-socket states (`unbound`, `bound`,
// `listening`, `connecting`, `connected`, `closed`; TcpSocketOperationalSemantics-0.3.0) and, for each
// operation, the states it is valid in: outside them it is invalid-state. The P13 map holds no such table;
// TcpTransitionRows is built from the map's rows (connect consumes core-cpp's socket, so a second one is
// invalid-state; listen after connect is invalid-state, the host tracks it) and from the WIT's "Typical
// errors" of each function, which the comments quote, plus D4's set-listen-backlog-size while connecting or
// connected.

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>
#include <utility>

namespace isoline::wasi::sockets
{

/// Where a TCP socket is (D4).
enum class TcpState : uint8_t
{
    Unbound,    ///< Created; neither bound nor connected.
    Bound,      ///< Bound by the guest.
    Connecting, ///< A connect is in flight.
    Connected,  ///< Connected, or accepted from a listener.
    Listening,  ///< Listening; its accept stream given out.
    Closed,     ///< A connect failed or was denied: "the only valid action left is to drop the socket".
};

/// The states an operation is valid in, as a mask: bit i for TcpState i.
using TcpStates = uint8_t;

/// @return The mask of @p states.
template <typename... States>
[[nodiscard]] constexpr TcpStates statesOf(States... states) noexcept
{
    return static_cast<TcpStates>(((1U << std::to_underlying(states)) | ... | 0U));
}

/// Every state but Closed: "TCP socket methods may always return error(invalid-state) when in the closed
/// state" (WIT).
inline constexpr auto OpenStates = statesOf(
    TcpState::Unbound, TcpState::Bound, TcpState::Connecting, TcpState::Connected, TcpState::Listening);

/// One operation and the states it is valid in.
struct TcpTransitionRow
{
    std::string_view operation; ///< The tcp-socket method's WIT name.
    TcpStates allowed = 0;      ///< Where it is valid; elsewhere invalid-state.
};

/// Every tcp-socket method but the infallible getters (get-is-listening, get-address-family).
inline constexpr auto TcpTransitionRows = std::to_array<TcpTransitionRow>({
    // "invalid-state: The socket is already bound. (EINVAL)" — a failed bind may be retried.
    { .operation = "bind", .allowed = statesOf(TcpState::Unbound) },
    // "invalid-state: The socket is already in the connecting / connected / listening state."
    { .operation = "connect", .allowed = statesOf(TcpState::Unbound, TcpState::Bound) },
    // "invalid-state: The socket is already in the connected state. / ... in the listening state." A listen
    // while connecting is the connect's consumed socket (the P13 map's BadHandle).
    { .operation = "listen", .allowed = statesOf(TcpState::Unbound, TcpState::Bound) },
    // "invalid-state: The socket is not in the connected state. (ENOTCONN)"
    { .operation = "send", .allowed = statesOf(TcpState::Connected) },
    { .operation = "receive", .allowed = statesOf(TcpState::Connected) },
    // "invalid-state: The socket is not bound to any local address."
    { .operation = "get-local-address",
      .allowed = statesOf(TcpState::Bound, TcpState::Connecting, TcpState::Connected, TcpState::Listening) },
    // "invalid-state: The socket is not connected to a remote address. (ENOTCONN)"
    { .operation = "get-remote-address", .allowed = statesOf(TcpState::Connected) },
    // "invalid-state: (set) The socket is in the connecting or connected state." Listening is not-supported,
    // the host's answer once the backlog was given to listen (the P13 map).
    { .operation = "set-listen-backlog-size",
      .allowed = statesOf(TcpState::Unbound, TcpState::Bound, TcpState::Listening) },
    { .operation = "get-keep-alive-enabled", .allowed = OpenStates },
    { .operation = "set-keep-alive-enabled", .allowed = OpenStates },
    { .operation = "get-keep-alive-idle-time", .allowed = OpenStates },
    { .operation = "set-keep-alive-idle-time", .allowed = OpenStates },
    { .operation = "get-keep-alive-interval", .allowed = OpenStates },
    { .operation = "set-keep-alive-interval", .allowed = OpenStates },
    { .operation = "get-keep-alive-count", .allowed = OpenStates },
    { .operation = "set-keep-alive-count", .allowed = OpenStates },
    { .operation = "get-hop-limit", .allowed = OpenStates },
    { .operation = "set-hop-limit", .allowed = OpenStates },
    { .operation = "get-receive-buffer-size", .allowed = OpenStates },
    { .operation = "set-receive-buffer-size", .allowed = OpenStates },
    { .operation = "get-send-buffer-size", .allowed = OpenStates },
    { .operation = "set-send-buffer-size", .allowed = OpenStates },
});

/// The tcp-socket methods TcpTransitionRows leaves out: they answer in every state.
inline constexpr auto TcpStatelessOperations =
    std::to_array<std::string_view>({ "get-is-listening", "get-address-family" });

/// Whether @p operation is valid in @p state.
/// @param operation The method's WIT name (checked: a row's).
/// @param state The socket's state.
/// @return Whether its row allows @p state.
[[nodiscard]] constexpr bool admits(std::string_view operation, TcpState state) noexcept
{
    auto const* const row = std::ranges::find(TcpTransitionRows, operation, &TcpTransitionRow::operation);
    return row != TcpTransitionRows.end() && (row->allowed & (1U << std::to_underlying(state))) != 0;
}

} // namespace isoline::wasi::sockets
