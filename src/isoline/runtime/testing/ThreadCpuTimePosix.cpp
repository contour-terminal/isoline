// SPDX-License-Identifier: Apache-2.0
#include <cstdint>
#include <ctime>

#include <isoline/runtime/testing/ThreadCpuTime.hpp>

namespace isoline::runtime::testing
{

uint64_t threadCpuTicks() noexcept
{
    auto now = timespec {};
    if (::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now) != 0)
        return 0;
    return (static_cast<uint64_t>(now.tv_sec) * 1'000'000'000U) + static_cast<uint64_t>(now.tv_nsec);
}

} // namespace isoline::runtime::testing
