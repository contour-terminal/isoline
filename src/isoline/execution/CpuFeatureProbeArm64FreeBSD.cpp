// SPDX-License-Identifier: Apache-2.0
// The hardware-capability words on arm64 FreeBSD: elf_aux_info(AT_HWCAP) and elf_aux_info(AT_HWCAP2), whose
// bits follow Linux's. Unproven: no CI row builds or runs FreeBSD (docs/cross-compiling.md).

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
        std::to_array<int>({ AT_HWCAP, AT_HWCAP2 }); // elf_aux_info()'s type
    static_assert(AuxiliaryVectorTypes.size() == HardwareCapabilityWordCount);
} // namespace

std::optional<uint64_t> readHardwareCapabilityWord(HardwareCapabilityWord word) noexcept
{
    auto value = 0UL; // elf_aux_info() writes a u_long
    if (elf_aux_info(AuxiliaryVectorTypes[std::to_underlying(word)], &value, static_cast<int>(sizeof(value)))
        != 0)
        return std::nullopt;
    return uint64_t { value };
}

} // namespace isoline::execution
