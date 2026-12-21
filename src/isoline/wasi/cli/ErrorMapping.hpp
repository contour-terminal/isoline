// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:cli's error mapping (P14a Task 13): every core::net::NetErrorCode a standard stream fails with is one
// row of CliErrorRows; a system error that is a broken pipe on this operating system (PipeRows<OS>.cpp, which
// CMake selects) is `pipe`.

#include <core/net/NetError.hpp>

#include <array>
#include <span>
#include <utility>

#include <isoline/meta/EnumRows.hpp>
#include <isoline/wasi/generated/cli/types.hpp>

namespace isoline::wasi::cli
{

using generated::cli::types::ErrorCode;

/// One row of CliErrorRows.
struct CliErrorRow
{
    core::net::NetErrorCode from = core::net::NetErrorCode::Ok; ///< The stream's error; the row's index.
    ErrorCode to = ErrorCode::Io;                               ///< What the guest is told.
};

/// Every NetErrorCode, one row each, in enumerator order.
inline constexpr auto CliErrorRows = std::to_array<CliErrorRow>({
    { .from = core::net::NetErrorCode::Ok, .to = ErrorCode::Io },
    { .from = core::net::NetErrorCode::Eof, .to = ErrorCode::Pipe },
    { .from = core::net::NetErrorCode::Cancelled, .to = ErrorCode::Io },
    { .from = core::net::NetErrorCode::Timeout, .to = ErrorCode::Io },
    { .from = core::net::NetErrorCode::WouldBlock, .to = ErrorCode::Io },
    { .from = core::net::NetErrorCode::BadHandle, .to = ErrorCode::Io },
    { .from = core::net::NetErrorCode::ConnReset, .to = ErrorCode::Pipe },
    { .from = core::net::NetErrorCode::ConnRefused, .to = ErrorCode::Io },
    { .from = core::net::NetErrorCode::AddressInUse, .to = ErrorCode::Io },
    { .from = core::net::NetErrorCode::AddressNotAvail, .to = ErrorCode::Io },
    { .from = core::net::NetErrorCode::AddressError, .to = ErrorCode::Io },
    { .from = core::net::NetErrorCode::HostUnreach, .to = ErrorCode::Io },
    { .from = core::net::NetErrorCode::PermissionDenied, .to = ErrorCode::Io },
    { .from = core::net::NetErrorCode::Unsupported, .to = ErrorCode::Io },
    { .from = core::net::NetErrorCode::MessageTooLarge, .to = ErrorCode::Io },
    { .from = core::net::NetErrorCode::SystemError, .to = ErrorCode::Io },
    { .from = core::net::NetErrorCode::ResourceExhausted, .to = ErrorCode::Io },
    { .from = core::net::NetErrorCode::NameNotFound, .to = ErrorCode::Io },
    { .from = core::net::NetErrorCode::ResolverTemporaryFailure, .to = ErrorCode::Io },
});
/// The last NetErrorCode before Last: a code core-cpp adds after it fails the assertion below.
inline constexpr auto LastNetErrorCode = core::net::NetErrorCode::ResolverTemporaryFailure;
static_assert(std::to_underlying(LastNetErrorCode) + 1 == std::to_underlying(core::net::NetErrorCode::Last),
              "a NetErrorCode was added: give it a row in CliErrorRows");
static_assert(meta::firstMisplacedRow<LastNetErrorCode>(CliErrorRows, &CliErrorRow::from)
                  == meta::NoMisplacedRow,
              "CliErrorRows must hold one row per NetErrorCode, at the index of its enumerator");

/// The system codes that are a broken pipe on this operating system: its row of PipeRows<OS>.cpp.
[[nodiscard]] std::span<int const> pipeSystemCodes() noexcept;

/// What the guest is told of @p error: its CliErrorRows row, but `pipe` for a system error that is a broken
/// pipe here.
[[nodiscard]] ErrorCode cliErrorOf(core::net::NetError const& error) noexcept;

} // namespace isoline::wasi::cli
