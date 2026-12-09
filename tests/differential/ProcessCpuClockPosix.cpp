// SPDX-License-Identifier: Apache-2.0
#include <chrono>
#include <ctime>

#include "ProcessCpuClock.hpp"

namespace isoline::differential
{

core::SteadyTimePoint ProcessCpuClock::now() const noexcept
{
    auto cpu = timespec {};
    if (::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu) != 0)
        return core::SteadyTimePoint {};
    return core::SteadyTimePoint { std::chrono::duration_cast<core::SteadyDuration>(
        std::chrono::seconds { cpu.tv_sec } + std::chrono::nanoseconds { cpu.tv_nsec }) };
}

} // namespace isoline::differential
