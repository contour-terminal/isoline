// SPDX-License-Identifier: Apache-2.0
// The sysctls on arm64 macOS: sysctlbyname() of an integer hw.optional.arm flag.

#include <sys/sysctl.h>

#include <cstddef>
#include <cstdint>
#include <optional>

#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

std::optional<bool> readSysctlFlag(char const* name) noexcept
{
    // A name the kernel does not know (an older macOS) fails; the flags are 32-bit integers.
    auto value = int32_t { 0 };
    auto size = sizeof(value);
    if (sysctlbyname(name, &value, &size, nullptr, 0) != 0 || size != sizeof(value))
        return std::nullopt;
    return value == 1;
}

} // namespace isoline::execution
