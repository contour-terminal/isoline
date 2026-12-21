// SPDX-License-Identifier: Apache-2.0
#pragma once
// The implicit binds (P14b D2): every WIT operation that may bind a socket the guest left unbound, and how
// the network policy checks it. A listen binds explicitly (the host does it, as Windows requires anyway) and
// is checked as a bind of the family's wildcard address at port 0, then as a listen of the address bound. A
// connect, or a UDP send, takes the kernel's ephemeral source and is governed by its Connect check alone.

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

namespace isoline::wasi::policy
{

/// How the policy checks the implicit bind of an operation on an unbound socket.
enum class ImplicitBindCheck : uint8_t
{
    NotChecked,             ///< The operation's own Connect check governs; the source is the kernel's.
    BindWildcardThenListen, ///< A Bind of the family's wildcard at port 0, then a Listen of the bound
                            ///< address.
};

/// One operation that may bind implicitly.
struct ImplicitBindRow
{
    std::string_view operation; ///< The WIT resource and method: `tcp-socket.listen`.
    ImplicitBindCheck check;    ///< How its implicit bind is checked.
};

/// Every operation that may bind implicitly (D2): one row each.
inline constexpr auto ImplicitBindRows = std::to_array<ImplicitBindRow>({
    { .operation = "tcp-socket.listen", .check = ImplicitBindCheck::BindWildcardThenListen },
    { .operation = "tcp-socket.connect", .check = ImplicitBindCheck::NotChecked },
    { .operation = "udp-socket.connect", .check = ImplicitBindCheck::NotChecked },
    { .operation = "udp-socket.send", .check = ImplicitBindCheck::NotChecked },
});

/// The check of @p operation's implicit bind.
/// @param operation The WIT resource and method.
/// @return Its row's check; NotChecked for an operation no row lists, which never binds implicitly.
[[nodiscard]] constexpr ImplicitBindCheck implicitBindCheckOf(std::string_view operation) noexcept
{
    auto const* const row = std::ranges::find(ImplicitBindRows, operation, &ImplicitBindRow::operation);
    return row == ImplicitBindRows.end() ? ImplicitBindCheck::NotChecked : row->check;
}

} // namespace isoline::wasi::policy
