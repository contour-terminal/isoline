// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace isoline::wasi
{

/// What a guest may do in a granted directory.
enum class DirectoryAccess : uint8_t
{
    ReadOnly,  ///< Read files and directories (`--read-only-dir`).
    ReadWrite, ///< Read, write and change the directory (`--dir`).
};

/// One directory granted to the guest: a preopen (D9).
struct DirectoryGrant
{
    std::filesystem::path hostDirectory;                ///< The directory on the host.
    std::string guestPath;                              ///< What the guest calls it (get-directories).
    DirectoryAccess access = DirectoryAccess::ReadOnly; ///< What it may do there.
};

/// One environment variable granted to the guest.
struct EnvironmentVariable
{
    std::string name;  ///< Its name.
    std::string value; ///< Its value.
};

/// Everything the guest is granted (D9): what is not listed, it does not get.
struct Grants
{
    std::vector<std::string> arguments;                 ///< Its arguments; [0] is the component's basename.
    std::vector<EnvironmentVariable> environment;       ///< Its environment.
    std::vector<DirectoryGrant> directories;            ///< Its preopens.
    std::optional<std::string> initialWorkingDirectory; ///< What get-initial-cwd answers; none by default.
};

} // namespace isoline::wasi
