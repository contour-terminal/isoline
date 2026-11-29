// SPDX-License-Identifier: Apache-2.0
// HostCpuFeatureProbe on an architecture without a compiler: the empty set, the architecture's baseline.

#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

compiler::machine::CpuFeatures HostCpuFeatureProbe::features() const noexcept
{
    return {};
}

} // namespace isoline::execution
