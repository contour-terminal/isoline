// SPDX-License-Identifier: Apache-2.0
// The hardware-capability words on arm64 Linux: getauxval(AT_HWCAP) and getauxval(AT_HWCAP2).

#include <sys/auxv.h>

#include <cstdint>
#include <optional>

#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

namespace
{
    /// The auxiliary vector type of @p word: getauxval()'s type.
    [[nodiscard]] constexpr unsigned long auxiliaryVectorTypeOf(HardwareCapabilityWord word) noexcept
    {
        static_assert(LastHardwareCapabilityWord == HardwareCapabilityWord::Hwcap2,
                      "a hardware-capability word without its auxiliary vector type");
        return word == HardwareCapabilityWord::Hwcap ? AT_HWCAP : AT_HWCAP2;
    }
} // namespace

std::optional<uint64_t> readHardwareCapabilityWord(HardwareCapabilityWord word) noexcept
{
    // A word the kernel does not provide reads 0: no feature of it.
    return uint64_t { getauxval(auxiliaryVectorTypeOf(word)) };
}

} // namespace isoline::execution
