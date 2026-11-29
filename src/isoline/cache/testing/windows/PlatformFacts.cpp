// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/testing/PlatformFacts.hpp>

#include <windows.h>

namespace isoline::cache::testing
{

namespace
{
    /// @return Whether this process runs under Wine, whose ntdll exports wine_get_version.
    [[nodiscard]] bool runsUnderWine() noexcept
    {
        auto* const ntdll = ::GetModuleHandleW(L"ntdll.dll");
        return ntdll != nullptr && ::GetProcAddress(ntdll, "wine_get_version") != nullptr;
    }
} // namespace

bool renameReplacesAnOpenFile() noexcept
{
    // Windows replaces with POSIX semantics where every handle on the old file shares delete; Wine refuses.
    return !runsUnderWine();
}

} // namespace isoline::cache::testing
