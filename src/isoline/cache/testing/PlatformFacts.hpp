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

/// A bool because the name asks the question.
/// @return Whether a rename or a removal refused with Access means another program holds the file open:
///         on Windows (a sharing violation) it does; on POSIX, EACCES is a real denial of permission.
[[nodiscard]] bool accessRefusalIsContention() noexcept;

} // namespace isoline::cache::testing
