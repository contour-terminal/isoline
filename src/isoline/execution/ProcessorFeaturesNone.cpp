// SPDX-License-Identifier: Apache-2.0
// The processor features on a build whose system has none for it (Linux, FreeBSD, macOS, x86-64).

#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

std::optional<bool> readProcessorFeature(uint32_t /*feature*/) noexcept
{
    return std::nullopt;
}

} // namespace isoline::execution
