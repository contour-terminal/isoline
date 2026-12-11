// SPDX-License-Identifier: Apache-2.0
// cpuFeatureCapInForce() in a build without the tests' cap (ISOLINE_TEST_CPU_FEATURE_CAP off, as it is
// without ISOLINE_TESTING): none, and nothing is read.

#include <isoline/execution/CpuFeatureCap.hpp>

namespace isoline::execution
{

std::optional<CpuFeatureCap> cpuFeatureCapInForce() noexcept
{
    return std::nullopt;
}

} // namespace isoline::execution
