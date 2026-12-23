// SPDX-License-Identifier: Apache-2.0
// The POSIX row of the clocks' resolutions (CMake-selected): clock_gettime counts nanoseconds.
#include <isoline/wasi/clocks/HostClocks.hpp>

namespace isoline::wasi::clocks
{

ClockResolutions clockResolutions() noexcept
{
    return ClockResolutions { .monotonic = 1, .system = 1 };
}

} // namespace isoline::wasi::clocks
