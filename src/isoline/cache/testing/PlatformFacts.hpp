// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file
/// What the cache's native tests must know about the system they run on, decided by a CMake-selected
/// source per OS rather than an #ifdef in a test.

namespace isoline::cache::testing
{

/// A bool because the name asks the question.
/// @return Whether a rename onto a name replaces the file even while another handle holds it open: POSIX
///         and Windows do; Wine refuses it (Access), which D12 makes a store failure, not a torn entry.
[[nodiscard]] bool renameReplacesAnOpenFile() noexcept;

} // namespace isoline::cache::testing
