// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>

#include <string>
#include <vector>

#include <isoline/wit/Resolve.hpp>
#include <isoline/wit/WitError.hpp>
#include <isoline/wit/WitLimits.hpp>

namespace isoline::wit::loader
{

/// Reads WIT package directories through core::fs: each directory beneath @p root is one package, its
/// `.wit` regular files read in name order (byte order of their UTF-8 names), each at most
/// WitLimits::maxSourceBytes, at most WitLimits::maxFiles in all. Subdirectories and other entries are
/// not read: a package's dependencies are packages of their own, named by the caller.
/// @param root The directory the paths are beneath (not null); every open is resolved beneath it. A
///             pointer, as a coroutine takes no reference: it must outlive the task.
/// @param directories The packages' directories, relative to @p root.
/// @param limits The caps on what reading may cost.
/// @return One source per directory, in the order given; or `Unreadable` naming the path and core::fs's
///         error, `TooManyFiles`, or `SourceTooLarge`.
[[nodiscard]] core::async::Task<WitResult<std::vector<PackageSource>>> loadPackageDirectories(
    core::fs::IDescriptor* root, std::vector<std::string> directories, WitLimits limits);

} // namespace isoline::wit::loader
