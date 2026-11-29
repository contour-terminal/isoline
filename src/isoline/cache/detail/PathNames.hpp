// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file
/// The names the cache walks by: what a single component is, and how a diagnostic's path is spelled.

#include <core/fs/PathPolicy.hpp>

#include <string>
#include <string_view>

namespace isoline::cache::detail
{

/// @param name A component of a path the cache walks (a key directory, a cache directory).
/// @param policy The name rules of the file system it is created on (core::fs::nativePathPolicy()).
/// @return Whether @p name is a single name: not empty, not `.` or `..`, and holding no NUL, none of
///         @p policy's separators (`/`; `\\` too on Windows) and none of its forbidden characters.
[[nodiscard]] bool isSingleName(std::string_view name, core::fs::PathPolicy const& policy) noexcept;

/// @param name A component.
/// @return Whether @p name is a single name under the operating system's path policy.
[[nodiscard]] bool isNativeName(std::string const& name) noexcept;

/// @param directory A `/`-separated path, or empty for the base.
/// @param name A name in it.
/// @return The path of @p name, `/`-separated.
[[nodiscard]] std::string joined(std::string_view directory, std::string_view name);

} // namespace isoline::cache::detail
