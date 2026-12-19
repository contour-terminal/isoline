// SPDX-License-Identifier: Apache-2.0
// The processor features on arm64 Windows: IsProcessorFeaturePresent() of a PF_ARM_… number, which an older
// Windows that does not know it answers with FALSE.

#include <cstdint>
#include <optional>

#include <windows.h>

#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

std::optional<bool> readProcessorFeature(uint32_t feature) noexcept
{
    return IsProcessorFeaturePresent(static_cast<DWORD>(feature)) != FALSE;
}

} // namespace isoline::execution
