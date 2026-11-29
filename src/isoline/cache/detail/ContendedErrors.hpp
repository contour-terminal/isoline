// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file
/// Which refusals of a rename onto an entry, or of its removal, mean that another program holds the entry
/// open, rather than that the operation is denied. The rows differ per OS, so each OS has its source,
/// selected by CMake: ContendedErrorsPosix.cpp, ContendedErrorsWindows.cpp.

#include <core/fs/FsError.hpp>

#include <span>

namespace isoline::cache::detail
{

/// @return The codes a rename onto an entry, or its removal, answers when another program holds it open:
///         Busy everywhere (a file system that refuses to replace a file in use); on Windows also Access, a
///         sharing violation of a handle that does not share deletion. On POSIX an Access (EACCES) is a real
///         denial of permission, and so no row.
[[nodiscard]] std::span<core::fs::FsErrorCode const> contendedErrors() noexcept;

} // namespace isoline::cache::detail
