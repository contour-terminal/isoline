// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/testing/PlatformFacts.hpp>

namespace isoline::cache::testing
{

bool renameReplacesAnOpenFile() noexcept
{
    // rename(2) replaces the name; an open handle keeps the old file.
    return true;
}

bool accessRefusalIsContention() noexcept
{
    // EACCES on rename(2) or unlink(2) is a directory the user may not write: no other program's doing.
    return false;
}

} // namespace isoline::cache::testing
