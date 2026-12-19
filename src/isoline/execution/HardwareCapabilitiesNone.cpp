// SPDX-License-Identifier: Apache-2.0
// The hardware-capability words on a build whose system has none for it (macOS, Windows, x86-64).

#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

std::optional<uint64_t> readHardwareCapabilityWord(HardwareCapabilityWord /*word*/) noexcept
{
    return std::nullopt;
}

} // namespace isoline::execution
