// SPDX-License-Identifier: Apache-2.0
// HostCpuFeatureProbe on arm64: what the operating system reports, through its readers (the
// hardware-capability words on Linux and FreeBSD, the sysctls on macOS, none on Windows), by
// Arm64FeatureTable.

#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

compiler::machine::CpuFeatures HostCpuFeatureProbe::features() const noexcept
{
    return operatingSystemFeaturesOf(
        [](HardwareCapabilityWord word) noexcept { return readHardwareCapabilityWord(word); },
        [](char const* name) noexcept { return readSysctlFlag(name); });
}

} // namespace isoline::execution
