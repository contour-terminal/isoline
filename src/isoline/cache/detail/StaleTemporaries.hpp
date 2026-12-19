// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/FsError.hpp>

#include <cstdint>
#include <expected>
#include <string_view>

namespace isoline::cache::detail
{

/// Says whether a name is one of a writer's temporaries, and so may be swept.
using TemporaryNamePredicate = bool (*)(std::string_view name) noexcept;

/// Removes from @p directory what writers that died left behind: every file whose name @p isTemporary
/// accepts, modified before @p cutoff, its age read from its own handle (opened without following a link),
/// so that what is removed is what was judged stale. An unrepresentable name is skipped; a temporary that
/// cannot be opened, stated or removed is left for a later sweep.
/// @p directory is borrowed: it outlives the returned task.
/// @param directory The directory the temporaries lie in.
/// @param cutoff The time before which a temporary is stale.
/// @param isTemporary Which names are temporaries'; no other is touched.
/// @return How many were removed, or what refused listing the directory.
[[nodiscard]] core::async::Task<std::expected<std::uint32_t, core::fs::FsError>> removeStaleTemporaries(
    core::fs::IDescriptor* directory, core::fs::FileTime cutoff, TemporaryNamePredicate isTemporary);

} // namespace isoline::cache::detail
