// SPDX-License-Identifier: Apache-2.0
// cpuFeatureCapInForce() in a test build on macOS: ISOLINE_CPU_FEATURE_CAP from the environment block
// _NSGetEnviron() returns (a library cannot name `environ` there, environ(7)), read once.

#include <crt_externs.h>

#include <isoline/execution/CpuFeatureCap.hpp>

namespace isoline::execution
{

std::optional<CpuFeatureCap> cpuFeatureCapInForce() noexcept
{
    static auto const cap = cpuFeatureCapOrAbort(environmentValueOf(*_NSGetEnviron(), CpuFeatureCapVariable));
    return cap;
}

} // namespace isoline::execution
