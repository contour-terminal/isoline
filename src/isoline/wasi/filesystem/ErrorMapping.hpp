// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:filesystem's error mapping (P14a Task 14): every core::fs::FsErrorCode is one row of FsErrorRows,
// naming the WIT `error-code` case it becomes (the P13 map: 36 one-to-one, and WouldBlock, which has no case
// of its own, as `other(some("would-block"))`).

#include <core/fs/FsError.hpp>

#include <array>
#include <cstddef>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>
#include <variant>

#include <isoline/meta/EnumRows.hpp>
#include <isoline/wasi/generated/filesystem/types.hpp>

namespace isoline::wasi::filesystem
{

using generated::filesystem::types::ErrorCode;

/// One row of FsErrorRows.
struct FsErrorRow
{
    core::fs::FsErrorCode from = core::fs::FsErrorCode::Io; ///< The file system's code; the row's index.
    std::string_view to;                                    ///< The WIT case it becomes.
    std::optional<std::string_view> detail {};              ///< The payload of `other`.
};

/// Every FsErrorCode, one row each, in enumerator order.
inline constexpr auto FsErrorRows = std::to_array<FsErrorRow>({
    { .from = core::fs::FsErrorCode::Access, .to = "access", .detail = {} },
    { .from = core::fs::FsErrorCode::WouldBlock, .to = "other", .detail = "would-block" },
    { .from = core::fs::FsErrorCode::Already, .to = "already", .detail = {} },
    { .from = core::fs::FsErrorCode::BadDescriptor, .to = "bad-descriptor", .detail = {} },
    { .from = core::fs::FsErrorCode::Busy, .to = "busy", .detail = {} },
    { .from = core::fs::FsErrorCode::Deadlock, .to = "deadlock", .detail = {} },
    { .from = core::fs::FsErrorCode::Quota, .to = "quota", .detail = {} },
    { .from = core::fs::FsErrorCode::Exist, .to = "exist", .detail = {} },
    { .from = core::fs::FsErrorCode::FileTooLarge, .to = "file-too-large", .detail = {} },
    { .from = core::fs::FsErrorCode::IllegalByteSequence, .to = "illegal-byte-sequence", .detail = {} },
    { .from = core::fs::FsErrorCode::InProgress, .to = "in-progress", .detail = {} },
    { .from = core::fs::FsErrorCode::Interrupted, .to = "interrupted", .detail = {} },
    { .from = core::fs::FsErrorCode::Invalid, .to = "invalid", .detail = {} },
    { .from = core::fs::FsErrorCode::Io, .to = "io", .detail = {} },
    { .from = core::fs::FsErrorCode::IsDirectory, .to = "is-directory", .detail = {} },
    { .from = core::fs::FsErrorCode::Loop, .to = "loop", .detail = {} },
    { .from = core::fs::FsErrorCode::TooManyLinks, .to = "too-many-links", .detail = {} },
    { .from = core::fs::FsErrorCode::MessageSize, .to = "message-size", .detail = {} },
    { .from = core::fs::FsErrorCode::NameTooLong, .to = "name-too-long", .detail = {} },
    { .from = core::fs::FsErrorCode::NoDevice, .to = "no-device", .detail = {} },
    { .from = core::fs::FsErrorCode::NoEntry, .to = "no-entry", .detail = {} },
    { .from = core::fs::FsErrorCode::NoLock, .to = "no-lock", .detail = {} },
    { .from = core::fs::FsErrorCode::InsufficientMemory, .to = "insufficient-memory", .detail = {} },
    { .from = core::fs::FsErrorCode::InsufficientSpace, .to = "insufficient-space", .detail = {} },
    { .from = core::fs::FsErrorCode::NotDirectory, .to = "not-directory", .detail = {} },
    { .from = core::fs::FsErrorCode::NotEmpty, .to = "not-empty", .detail = {} },
    { .from = core::fs::FsErrorCode::NotRecoverable, .to = "not-recoverable", .detail = {} },
    { .from = core::fs::FsErrorCode::Unsupported, .to = "unsupported", .detail = {} },
    { .from = core::fs::FsErrorCode::NoTty, .to = "no-tty", .detail = {} },
    { .from = core::fs::FsErrorCode::NoSuchDevice, .to = "no-such-device", .detail = {} },
    { .from = core::fs::FsErrorCode::Overflow, .to = "overflow", .detail = {} },
    { .from = core::fs::FsErrorCode::NotPermitted, .to = "not-permitted", .detail = {} },
    { .from = core::fs::FsErrorCode::Pipe, .to = "pipe", .detail = {} },
    { .from = core::fs::FsErrorCode::ReadOnly, .to = "read-only", .detail = {} },
    { .from = core::fs::FsErrorCode::InvalidSeek, .to = "invalid-seek", .detail = {} },
    { .from = core::fs::FsErrorCode::TextFileBusy, .to = "text-file-busy", .detail = {} },
    { .from = core::fs::FsErrorCode::CrossDevice, .to = "cross-device", .detail = {} },
});

/// The last FsErrorCode before Last: a code core-cpp adds after it fails the assertion below.
inline constexpr auto LastFsErrorCode = core::fs::FsErrorCode::CrossDevice;
static_assert(std::to_underlying(LastFsErrorCode) + 1 == std::to_underlying(core::fs::FsErrorCode::Last),
              "an FsErrorCode was added: give it a row in FsErrorRows");
static_assert(meta::firstMisplacedRow<LastFsErrorCode>(FsErrorRows, &FsErrorRow::from)
                  == meta::NoMisplacedRow,
              "FsErrorRows must hold one row per FsErrorCode, at the index of its enumerator");

namespace detail
{
    /// The index of the ErrorCode case labelled @p label; the variant's size when none is.
    template <std::size_t... Index>
    [[nodiscard]] constexpr std::size_t caseIndexOf(std::string_view label,
                                                    std::index_sequence<Index...> /*cases*/)
    {
        auto found = sizeof...(Index);
        for (auto const [index, caseLabel]:
             std::views::zip(std::views::iota(std::size_t { 0 }),
                             std::array { std::variant_alternative_t<Index, ErrorCode>::Label... }))
            if (caseLabel == label && found == sizeof...(Index))
                found = index;
        return found;
    }
} // namespace detail

/// The index of the ErrorCode case labelled @p label; the variant's size when none is.
[[nodiscard]] constexpr std::size_t caseIndexOf(std::string_view label)
{
    return detail::caseIndexOf(label, std::make_index_sequence<std::variant_size_v<ErrorCode>> {});
}

/// Whether every row names a case of ErrorCode, and only `other` carries a detail.
[[nodiscard]] constexpr bool rowsNameCases()
{
    for (auto const& row: FsErrorRows)
        if (caseIndexOf(row.to) == std::variant_size_v<ErrorCode>
            || (row.detail.has_value() != (row.to == "other")))
            return false;
    return true;
}
static_assert(rowsNameCases(), "every row of FsErrorRows must name a case of the WIT error-code");

/// What the guest is told of @p code: its row's case.
[[nodiscard]] ErrorCode fsErrorOf(core::fs::FsErrorCode code);

/// What the guest is told of @p error.
[[nodiscard]] inline ErrorCode fsErrorOf(core::fs::FsError const& error)
{
    return fsErrorOf(error.code);
}

} // namespace isoline::wasi::filesystem
