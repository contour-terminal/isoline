// SPDX-License-Identifier: Apache-2.0
// cpuFeatureCapInForce() in a test build on a POSIX system but macOS: ISOLINE_CPU_FEATURE_CAP from `environ`,
// read once.

#include <unistd.h>

#include <isoline/execution/CpuFeatureCap.hpp>

namespace isoline::execution
{

std::optional<CpuFeatureCap> cpuFeatureCapInForce() noexcept
{
    static auto const cap = cpuFeatureCapOrAbort(environmentValueOf(environ, CpuFeatureCapVariable));
    return cap;
}

} // namespace isoline::execution
