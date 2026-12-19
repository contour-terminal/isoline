// SPDX-License-Identifier: Apache-2.0
// UncappedHostCpuFeatureProbe on x86-64: CPUID and XGETBV, read by CpuidFeatureTable.

#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

compiler::machine::CpuFeatures UncappedHostCpuFeatureProbe::features() const noexcept
{
    return cpuidFeaturesOf([](uint32_t leaf, uint32_t subleaf) noexcept { return cpuid(leaf, subleaf); },
                           []() noexcept { return readXcr0(); });
}

} // namespace isoline::execution
