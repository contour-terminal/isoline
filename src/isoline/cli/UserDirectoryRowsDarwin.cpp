// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/UserDirectories.hpp>

// The host's user directories, chosen by CMake: DarwinUserDirectories.
namespace isoline::cli
{

UserDirectoryTable const& hostUserDirectories() noexcept
{
    return DarwinUserDirectories;
}

} // namespace isoline::cli
