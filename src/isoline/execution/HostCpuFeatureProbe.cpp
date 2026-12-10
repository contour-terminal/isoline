// SPDX-License-Identifier: Apache-2.0
// HostCpuFeatureProbe: the running CPU within the cap in force, which only a test build has
// (CpuFeatureCap.hpp).

#include <isoline/execution/CpuFeatureCap.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

compiler::machine::CpuFeatures HostCpuFeatureProbe::features() const noexcept
{
    auto const uncapped = UncappedHostCpuFeatureProbe {};
    return CappedCpuFeatureProbe { uncapped, cpuFeatureCapInForce() }.features();
}

} // namespace isoline::execution
