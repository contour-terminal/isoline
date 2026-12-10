// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <string_view>
#include <utility>

namespace isoline::cache
{

/// Why a per-user key could not be had (D6). The enumerators are the rows of KeyErrorTable, in the
/// same order; adding an error is adding an enumerator here and a row there.
enum class KeyError : std::uint8_t
{
    WrongSize,       ///< The key is not exactly MacKey::Bytes long.
    NotARegularFile, ///< The key's name is held by something else: a link, a FIFO, a directory, a device.
    Exposed,         ///< Someone other than its owner may read or write it.
    ForeignOwner,    ///< Another user owns it, and so may change who reaches it at any time.
    AccessUnknown,   ///< The file system cannot say who may reach it: refused, fail closed.
    Unreadable,      ///< It could not be opened or read.
    Unwritable,      ///< It could not be created.
    NotADirectory,   ///< A component of the key directory is something other than a directory.
    NotAName,        ///< A directory of the user's path has a name this system cannot create.
    NotAbsolute,     ///< The user's directory is not an absolute path (isoline#193): it is input, refused.
};

/// The last KeyError enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastKeyError = KeyError::NotAbsolute;

/// One key error and the words that describe it.
struct KeyErrorRow
{
    KeyError error;          ///< The error; equal to the row's index.
    std::string_view reason; ///< What is wrong with the file or directory, after its name.
};

/// Every key error, one row each, in KeyError order.
inline constexpr auto KeyErrorTable = std::to_array<KeyErrorRow>({
    { .error = KeyError::WrongSize, .reason = "is not exactly 32 bytes long" },
    { .error = KeyError::NotARegularFile, .reason = "is not a regular file" },
    { .error = KeyError::Exposed, .reason = "readable or writable by others" },
    { .error = KeyError::ForeignOwner, .reason = "owned by another user" },
    { .error = KeyError::AccessUnknown, .reason = "the file system cannot report who may access it" },
    { .error = KeyError::Unreadable, .reason = "cannot be read" },
    { .error = KeyError::Unwritable, .reason = "cannot be created" },
    { .error = KeyError::NotADirectory, .reason = "is not a directory" },
    { .error = KeyError::NotAName, .reason = "is not a name this system can create a directory by" },
    { .error = KeyError::NotAbsolute, .reason = "is not an absolute path" },
});

static_assert(KeyErrorTable.size() == static_cast<std::size_t>(std::to_underlying(LastKeyError)) + 1
                  && std::ranges::all_of(std::views::iota(std::size_t { 0 }, KeyErrorTable.size()),
                                         [](std::size_t index) {
                                             return static_cast<std::size_t>(
                                                        std::to_underlying(KeyErrorTable[index].error))
                                                    == index;
                                         }),
              "KeyErrorTable must hold one row per KeyError, at the index of its enumerator");

/// The words that describe @p error.
/// @param error The error.
/// @return Its row's reason in KeyErrorTable.
[[nodiscard]] constexpr std::string_view reasonOf(KeyError error) noexcept
{
    return KeyErrorTable[static_cast<std::size_t>(error)].reason;
}

} // namespace isoline::cache
