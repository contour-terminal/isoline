// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:sockets' error mappings. ip-name-lookup (P14b Task 6): every core::net::NetErrorCode a lookup fails
// with is one row of LookupErrorRows; a refusal of the policed resolver (PermissionDenied) is access-denied.
// The sockets' error-code (Task 7), the P13 map's table "wasi:sockets/types error-code -> net::NetErrorCode":
// one row of SocketErrorRows per NetErrorCode, and for a SystemError this operating system's rows of the
// codes core-cpp leaves unclassified (SocketSystemRows<OS>.cpp: connection-broken, connection-aborted and, by
// the map's notes from P13 Task 8's review, ENOTCONN as invalid-state).

#include <core/net/NetError.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/meta/EnumRows.hpp>
#include <isoline/wasi/generated/sockets/ipNameLookup.hpp>
#include <isoline/wasi/generated/sockets/types.hpp>

namespace isoline::wasi::sockets
{

/// The cases of ip-name-lookup's error-code a lookup failure can be.
enum class LookupError : uint8_t
{
    Other,                    ///< `other`, carrying the failure's words.
    AccessDenied,             ///< `access-denied`: the network policy refused the name.
    InvalidArgument,          ///< `invalid-argument`: the name is no host name.
    NameUnresolvable,         ///< `name-unresolvable`: the name does not exist or has no address.
    TemporaryResolverFailure, ///< `temporary-resolver-failure`: asking again later may succeed.
    PermanentResolverFailure, ///< `permanent-resolver-failure`.
};

/// One row of LookupErrorRows.
struct LookupErrorRow
{
    core::net::NetErrorCode from = core::net::NetErrorCode::Ok; ///< The lookup's error; the row's index.
    LookupError to = LookupError::Other;                        ///< What the guest is told.
};

/// Every NetErrorCode, one row each, in enumerator order.
inline constexpr auto LookupErrorRows = std::to_array<LookupErrorRow>({
    { .from = core::net::NetErrorCode::Ok, .to = LookupError::Other },
    { .from = core::net::NetErrorCode::Eof, .to = LookupError::Other },
    { .from = core::net::NetErrorCode::Cancelled, .to = LookupError::Other },
    { .from = core::net::NetErrorCode::Timeout, .to = LookupError::TemporaryResolverFailure },
    { .from = core::net::NetErrorCode::WouldBlock, .to = LookupError::Other },
    { .from = core::net::NetErrorCode::BadHandle, .to = LookupError::Other },
    { .from = core::net::NetErrorCode::ConnReset, .to = LookupError::Other },
    { .from = core::net::NetErrorCode::ConnRefused, .to = LookupError::Other },
    { .from = core::net::NetErrorCode::AddressInUse, .to = LookupError::Other },
    { .from = core::net::NetErrorCode::AddressNotAvail, .to = LookupError::Other },
    { .from = core::net::NetErrorCode::AddressError, .to = LookupError::PermanentResolverFailure },
    { .from = core::net::NetErrorCode::HostUnreach, .to = LookupError::Other },
    { .from = core::net::NetErrorCode::PermissionDenied, .to = LookupError::AccessDenied },
    { .from = core::net::NetErrorCode::Unsupported, .to = LookupError::Other },
    { .from = core::net::NetErrorCode::MessageTooLarge, .to = LookupError::Other },
    { .from = core::net::NetErrorCode::SystemError, .to = LookupError::Other },
    { .from = core::net::NetErrorCode::ResourceExhausted, .to = LookupError::Other },
    { .from = core::net::NetErrorCode::NameNotFound, .to = LookupError::NameUnresolvable },
    { .from = core::net::NetErrorCode::ResolverTemporaryFailure,
      .to = LookupError::TemporaryResolverFailure },
});
/// The last NetErrorCode before Last: a code core-cpp adds after it fails the assertion below.
inline constexpr auto LastLookupNetErrorCode = core::net::NetErrorCode::ResolverTemporaryFailure;
static_assert(std::to_underlying(LastLookupNetErrorCode) + 1
                  == std::to_underlying(core::net::NetErrorCode::Last),
              "a NetErrorCode was added: give it a row in LookupErrorRows");
static_assert(meta::firstMisplacedRow<LastLookupNetErrorCode>(LookupErrorRows, &LookupErrorRow::from)
                  == meta::NoMisplacedRow,
              "LookupErrorRows must hold one row per NetErrorCode, at the index of its enumerator");

/// The guest's error-code of @p error: @p error's LookupErrorRows row; `other` carries its words.
/// @param error The lookup's failure.
/// @return The error-code.
[[nodiscard]] generated::sockets::ipNameLookup::ErrorCode lookupErrorOf(core::net::NetError const& error);

/// The guest's error-code of @p error.
/// @param error The case.
/// @param words What `other` carries; ignored by every other case.
/// @return The error-code.
[[nodiscard]] generated::sockets::ipNameLookup::ErrorCode lookupErrorCodeOf(LookupError error,
                                                                            std::optional<std::string> words);

/// The cases of wasi:sockets/types' error-code, in the WIT's order.
enum class SocketError : uint8_t
{
    AccessDenied,       ///< `access-denied`: EACCES, EPERM; and the network policy's refusal.
    NotSupported,       ///< `not-supported`: EOPNOTSUPP, ENOPROTOOPT, EPFNOSUPPORT, EPROTONOSUPPORT.
    InvalidArgument,    ///< `invalid-argument`: EINVAL, EDESTADDRREQ, EAFNOSUPPORT; the host's checks.
    OutOfMemory,        ///< `out-of-memory`: ENOMEM, ENOBUFS; and the host's caps.
    Timeout,            ///< `timeout`: ETIMEDOUT.
    InvalidState,       ///< `invalid-state`: the operation is not valid in the socket's current state.
    AddressNotBindable, ///< `address-not-bindable`: EADDRNOTAVAIL.
    AddressInUse,       ///< `address-in-use`: EADDRINUSE.
    RemoteUnreachable,  ///< `remote-unreachable`: EHOSTUNREACH, EHOSTDOWN, ENETDOWN, ENETUNREACH, ENONET.
    ConnectionRefused,  ///< `connection-refused`: ECONNREFUSED.
    ConnectionBroken,   ///< `connection-broken`: EPIPE.
    ConnectionReset,    ///< `connection-reset`: ECONNRESET.
    ConnectionAborted,  ///< `connection-aborted`: ECONNABORTED.
    DatagramTooLarge,   ///< `datagram-too-large`: EMSGSIZE.
    Other,              ///< `other`, carrying the failure's words.
};

/// The WIT labels of SocketError, by enumerator.
inline constexpr auto SocketErrorLabels = std::to_array<std::string_view>({
    "access-denied",
    "not-supported",
    "invalid-argument",
    "out-of-memory",
    "timeout",
    "invalid-state",
    "address-not-bindable",
    "address-in-use",
    "remote-unreachable",
    "connection-refused",
    "connection-broken",
    "connection-reset",
    "connection-aborted",
    "datagram-too-large",
    "other",
});

/// One row of SocketErrorRows.
struct SocketErrorRow
{
    core::net::NetErrorCode from = core::net::NetErrorCode::Ok; ///< The socket's error; the row's index.
    SocketError to = SocketError::Other;                        ///< What the guest is told.
};

/// Every NetErrorCode, one row each, in enumerator order: the P13 map's table. `Eof` ends a stream and is no
/// error, `WouldBlock` never leaves core-cpp, `Ok` is no code, and the two lookup codes are ip-name-lookup's:
/// each is `other` should it ever reach a socket.
inline constexpr auto SocketErrorRows = std::to_array<SocketErrorRow>({
    { .from = core::net::NetErrorCode::Ok, .to = SocketError::Other },
    { .from = core::net::NetErrorCode::Eof, .to = SocketError::Other },
    { .from = core::net::NetErrorCode::Cancelled, .to = SocketError::Other },
    { .from = core::net::NetErrorCode::Timeout, .to = SocketError::Timeout },
    { .from = core::net::NetErrorCode::WouldBlock, .to = SocketError::Other },
    { .from = core::net::NetErrorCode::BadHandle, .to = SocketError::InvalidState },
    { .from = core::net::NetErrorCode::ConnReset, .to = SocketError::ConnectionReset },
    { .from = core::net::NetErrorCode::ConnRefused, .to = SocketError::ConnectionRefused },
    { .from = core::net::NetErrorCode::AddressInUse, .to = SocketError::AddressInUse },
    { .from = core::net::NetErrorCode::AddressNotAvail, .to = SocketError::AddressNotBindable },
    { .from = core::net::NetErrorCode::AddressError, .to = SocketError::Other },
    { .from = core::net::NetErrorCode::HostUnreach, .to = SocketError::RemoteUnreachable },
    { .from = core::net::NetErrorCode::PermissionDenied, .to = SocketError::AccessDenied },
    { .from = core::net::NetErrorCode::Unsupported, .to = SocketError::NotSupported },
    { .from = core::net::NetErrorCode::MessageTooLarge, .to = SocketError::DatagramTooLarge },
    { .from = core::net::NetErrorCode::SystemError, .to = SocketError::Other },
    { .from = core::net::NetErrorCode::ResourceExhausted, .to = SocketError::OutOfMemory },
    { .from = core::net::NetErrorCode::NameNotFound, .to = SocketError::Other },
    { .from = core::net::NetErrorCode::ResolverTemporaryFailure, .to = SocketError::Other },
});
static_assert(meta::firstMisplacedRow<LastLookupNetErrorCode>(SocketErrorRows, &SocketErrorRow::from)
                  == meta::NoMisplacedRow,
              "SocketErrorRows must hold one row per NetErrorCode, at the index of its enumerator");

/// The cases no NetErrorCode and no system row produces: the host decides them from the arguments it checks
/// (the P13 map's "P14 policy" rows).
inline constexpr auto HostPolicySocketErrors = std::to_array<SocketError>({ SocketError::InvalidArgument });

/// One system code core-cpp reports as SystemError that this operating system's row names a case for.
struct SocketSystemRow
{
    int systemCode = 0;                  ///< `NetError::systemCode`: an errno, or a WSA code on Windows.
    SocketError to = SocketError::Other; ///< What the guest is told.
};

/// This operating system's system rows (SocketSystemRows<OS>.cpp).
[[nodiscard]] std::span<SocketSystemRow const> socketSystemRows() noexcept;

/// The case of @p error: its SocketErrorRows row, or for a SystemError its system row when it has one.
/// @param error The failure.
/// @return The case.
[[nodiscard]] SocketError socketErrorOf(core::net::NetError const& error) noexcept;

/// The guest's error-code of @p error.
/// @param error The case.
/// @param words What `other` carries; ignored by every other case.
/// @return The error-code.
[[nodiscard]] generated::sockets::types::ErrorCode socketErrorCodeOf(SocketError error,
                                                                     std::optional<std::string> words);

/// The guest's error-code of @p error: socketErrorOf()'s case, `other` carrying its words.
/// @param error The failure.
/// @return The error-code.
[[nodiscard]] generated::sockets::types::ErrorCode socketErrorCodeOf(core::net::NetError const& error);

/// The guest's error-code @p error, without words.
/// @param error The case.
/// @return The error-code.
[[nodiscard]] generated::sockets::types::ErrorCode socketErrorCodeOf(SocketError error);

} // namespace isoline::wasi::sockets
