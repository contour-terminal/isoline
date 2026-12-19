// SPDX-License-Identifier: Apache-2.0
// cpuFeatureCapOrAbort(): a test build's reading of ISOLINE_CPU_FEATURE_CAP, which every operating system's
// cpuFeatureCapInForce() shares (cmake/IsolineCpuFeatureCap.cmake).

#include <cstdio>
#include <cstdlib>
#include <print>

#include <isoline/execution/CpuFeatureCap.hpp>

namespace isoline::execution
{

std::optional<CpuFeatureCap> cpuFeatureCapOrAbort(std::optional<std::string_view> value) noexcept
{
    auto const cap = cpuFeatureCapNamed(value);
    if (cap)
        return *cap;
    // uncovered-begin(unknown-cap-aborts)
    std::println(stderr, "{}", cpuFeatureCapRefusal(value.value_or(std::string_view {})));
    std::abort();
    // uncovered-end(unknown-cap-aborts)
}

} // namespace isoline::execution
