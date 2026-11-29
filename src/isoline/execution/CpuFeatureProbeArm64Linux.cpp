// SPDX-License-Identifier: Apache-2.0
// The hardware-capability words on arm64 Linux: getauxval(AT_HWCAP) and getauxval(AT_HWCAP2).

#include <sys/auxv.h>

#include <array>
#include <cstdint>
#include <optional>
#include <utility>

#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

namespace
{
    /// The auxiliary vector type of each HardwareCapabilityWord, by enumerator.
    constexpr auto AuxiliaryVectorTypes =
        std::to_array<unsigned long>({ AT_HWCAP, AT_HWCAP2 }); // getauxval()'s type
    static_assert(AuxiliaryVectorTypes.size() == HardwareCapabilityWordCount);
} // namespace

std::optional<uint64_t> readHardwareCapabilityWord(HardwareCapabilityWord word) noexcept
{
    // A word the kernel does not provide reads 0: no feature of it.
    return uint64_t { getauxval(AuxiliaryVectorTypes[std::to_underlying(word)]) };
}

} // namespace isoline::execution
