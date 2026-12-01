// SPDX-License-Identifier: Apache-2.0
#include <cstdint>

#include <windows.h>

#include <isoline/runtime/testing/ThreadCpuTime.hpp>

namespace isoline::runtime::testing
{

uint64_t threadCpuTicks() noexcept
{
    auto cycles = ULONG64 { 0 };
    if (::QueryThreadCycleTime(::GetCurrentThread(), &cycles) == 0)
        return 0;
    return static_cast<uint64_t>(cycles);
}

} // namespace isoline::runtime::testing
