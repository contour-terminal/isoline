// SPDX-License-Identifier: Apache-2.0
#pragma once
// How a test swaps two directory entries on this operating system (P14a Task 16, SwapStress): one row per
// platform, which CMake selects. Linux exchanges them atomically (renameat2(RENAME_EXCHANGE)); every other
// system with three renames, which races the same way, with a moment where one name is missing.

#include <expected>
#include <filesystem>
#include <string_view>
#include <system_error>

namespace isoline::wasi::testing
{

/// The swap of this operating system's row.
struct SwapRow
{
    std::string_view name; ///< How it swaps, for the report.
    /// Exchanges what @p first and @p second name.
    std::expected<void, std::error_code> (*exchange)(std::filesystem::path const& first,
                                                     std::filesystem::path const& second);
};

/// This operating system's row.
[[nodiscard]] SwapRow const& swapRow() noexcept;

} // namespace isoline::wasi::testing
