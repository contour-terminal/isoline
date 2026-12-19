// SPDX-License-Identifier: Apache-2.0
// CPUID and XGETBV on an architecture without them: no leaf exists, so every register reads zero, and no
// state component is saved.

#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::execution
{

CpuidRegisters cpuid(uint32_t /*leaf*/, uint32_t /*subleaf*/) noexcept
{
    return {};
}

uint64_t readXcr0() noexcept
{
    return 0;
}

} // namespace isoline::execution
