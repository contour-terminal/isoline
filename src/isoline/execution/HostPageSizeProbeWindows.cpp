// SPDX-License-Identifier: Apache-2.0
// HostPageSizeProbe on Windows: GetSystemInfo()'s page size.

#include <cstdint>

#include <isoline/execution/PageSizeProbe.hpp>

// windows.h defines min and max as macros, which break std::numeric_limits<…>::max() and std::min
// wherever they follow it; NOMINMAX leaves them out.
#define NOMINMAX
#include <windows.h>

namespace isoline::execution
{

uint64_t HostPageSizeProbe::pageSize() const noexcept
{
    auto info = SYSTEM_INFO {};
    GetSystemInfo(&info);
    return info.dwPageSize;
}

} // namespace isoline::execution
