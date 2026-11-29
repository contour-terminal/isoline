// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/testing/PlatformFacts.hpp>

namespace isoline::cache::testing
{

bool renameReplacesAnOpenFile() noexcept
{
    // rename(2) replaces the name; an open handle keeps the old file.
    return true;
}

} // namespace isoline::cache::testing
