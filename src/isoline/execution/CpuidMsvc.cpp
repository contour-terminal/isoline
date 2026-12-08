// SPDX-License-Identifier: Apache-2.0
// CPUID and XGETBV through MSVC's (and clang-cl's) <intrin.h> and <immintrin.h>.

#include <bit>

#include <immintrin.h>
#include <intrin.h>

#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

CpuidRegisters cpuid(uint32_t leaf, uint32_t subleaf) noexcept
{
    auto words = std::array<int, 4> {};
    __cpuidex(words.data(), static_cast<int>(leaf), static_cast<int>(subleaf));
    return std::bit_cast<CpuidRegisters>(words);
}

uint64_t readXcr0() noexcept
{
    return _xgetbv(0);
}

} // namespace isoline::execution
