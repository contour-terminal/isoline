// SPDX-License-Identifier: Apache-2.0
// CPUID through GCC's and Clang's <cpuid.h>, and XGETBV in inline assembly (the _xgetbv intrinsic needs
// -mxsave, which would let the compiler use XSAVE anywhere in this source).

#include <cpuid.h>

#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

CpuidRegisters cpuid(uint32_t leaf, uint32_t subleaf) noexcept
{
    auto registers = CpuidRegisters {};
    __cpuid_count(leaf, subleaf, registers[0], registers[1], registers[2], registers[3]);
    return registers;
}

uint64_t readXcr0() noexcept
{
    auto low = uint32_t {};
    auto high = uint32_t {};
    __asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(0U));
    return (uint64_t { high } << 32U) | low;
}

} // namespace isoline::execution
