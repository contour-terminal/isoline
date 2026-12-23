// SPDX-License-Identifier: Apache-2.0
// The Windows row of the clocks' resolutions (CMake-selected): the system counts in units of 100 nanoseconds.
#include <isoline/wasi/clocks/HostClocks.hpp>

namespace isoline::wasi::clocks
{

ClockResolutions clockResolutions() noexcept
{
    return ClockResolutions { .monotonic = 100, .system = 100 };
}

} // namespace isoline::wasi::clocks
