// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:sockets/ip-name-lookup's error mapping (P14b Task 6): every core::net::NetErrorCode a lookup fails
// with is one row of LookupErrorRows. A refusal of the policed resolver (PermissionDenied) is access-denied.

#include <core/net/NetError.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include <isoline/meta/EnumRows.hpp>
#include <isoline/wasi/generated/sockets/ipNameLookup.hpp>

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

} // namespace isoline::wasi::sockets
