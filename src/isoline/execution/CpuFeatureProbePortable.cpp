// SPDX-License-Identifier: Apache-2.0
// UncappedHostCpuFeatureProbe on an architecture without a compiler: the empty set, the architecture's
// baseline.

#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

compiler::machine::CpuFeatures UncappedHostCpuFeatureProbe::features() const noexcept
{
    return {};
}

} // namespace isoline::execution
