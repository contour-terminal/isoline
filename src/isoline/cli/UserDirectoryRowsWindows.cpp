// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/UserDirectories.hpp>

// The host's user directories, chosen by CMake: WindowsUserDirectories.
namespace isoline::cli
{

UserDirectoryTable const& hostUserDirectories() noexcept
{
    return WindowsUserDirectories;
}

} // namespace isoline::cli
