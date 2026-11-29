// SPDX-License-Identifier: Apache-2.0
// CPUID on an architecture without it: no leaf exists, so every register reads zero.

#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

CpuidRegisters cpuid(uint32_t /*leaf*/, uint32_t /*subleaf*/) noexcept
{
    return {};
}

} // namespace isoline::execution
