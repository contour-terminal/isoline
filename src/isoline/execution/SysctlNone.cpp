// SPDX-License-Identifier: Apache-2.0
// The sysctls on a build whose system has none for it (Linux, FreeBSD, Windows, x86-64).

#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

std::optional<bool> readSysctlFlag(char const* /*name*/) noexcept
{
    return std::nullopt;
}

} // namespace isoline::execution
