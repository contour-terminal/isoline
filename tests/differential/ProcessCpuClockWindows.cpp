// SPDX-License-Identifier: Apache-2.0
#include <chrono>
#include <cstdint>

#include <windows.h>

#include "ProcessCpuClock.hpp"

namespace isoline::differential
{

namespace
{
    /// The ticks a FILETIME holds: 100 ns each.
    using FileTimeTicks = std::chrono::duration<int64_t, std::ratio<1, 10'000'000>>;

    /// @p time's ticks.
    [[nodiscard]] FileTimeTicks ticksOf(FILETIME const& time) noexcept
    {
        return FileTimeTicks { static_cast<int64_t>((static_cast<uint64_t>(time.dwHighDateTime) << 32U)
                                                    | time.dwLowDateTime) };
    }
} // namespace

core::SteadyTimePoint ProcessCpuClock::now() const noexcept
{
    auto creation = FILETIME {};
    auto exit = FILETIME {};
    auto kernel = FILETIME {};
    auto user = FILETIME {};
    if (::GetProcessTimes(::GetCurrentProcess(), &creation, &exit, &kernel, &user) == 0)
        return core::SteadyTimePoint {};
    return core::SteadyTimePoint { std::chrono::duration_cast<core::SteadyDuration>(ticksOf(kernel)
                                                                                    + ticksOf(user)) };
}

} // namespace isoline::differential
