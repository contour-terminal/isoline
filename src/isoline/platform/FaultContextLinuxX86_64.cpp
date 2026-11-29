// SPDX-License-Identifier: Apache-2.0
// Linux x86-64: ucontext_t::uc_mcontext.gregs, indexed by REG_*.
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include <ucontext.h>

#include <isoline/platform/NativeFaultContext.hpp>

namespace isoline::platform
{

namespace
{
    /// The byte offset of gregs[@p index].
    constexpr std::size_t slotOf(int index) noexcept
    {
        return static_cast<std::size_t>(index) * sizeof(greg_t);
    }

    /// RegisterTable's numbers to gregs (rax 0 … r15 15).
    constexpr auto RegisterSlotTable = std::to_array<RegisterSlotRow>({
        { .number = 0, .offset = slotOf(REG_RAX) },
        { .number = 1, .offset = slotOf(REG_RCX) },
        { .number = 2, .offset = slotOf(REG_RDX) },
        { .number = 3, .offset = slotOf(REG_RBX) },
        { .number = 4, .offset = slotOf(REG_RSP) },
        { .number = 5, .offset = slotOf(REG_RBP) },
        { .number = 6, .offset = slotOf(REG_RSI) },
        { .number = 7, .offset = slotOf(REG_RDI) },
        { .number = 8, .offset = slotOf(REG_R8) },
        { .number = 9, .offset = slotOf(REG_R9) },
        { .number = 10, .offset = slotOf(REG_R10) },
        { .number = 11, .offset = slotOf(REG_R11) },
        { .number = 12, .offset = slotOf(REG_R12) },
        { .number = 13, .offset = slotOf(REG_R13) },
        { .number = 14, .offset = slotOf(REG_R14) },
        { .number = 15, .offset = slotOf(REG_R15) },
    });

    /// The register block: gregs.
    void const* blockOf(void const* context) noexcept
    {
        return static_cast<ucontext_t const*>(context)->uc_mcontext.gregs;
    }
} // namespace

std::span<RegisterSlotRow const> registerSlotRows() noexcept
{
    return RegisterSlotTable;
}

std::uintptr_t nativeProgramCounter(void const* context) noexcept
{
    return registerAt(blockOf(context), slotOf(REG_RIP));
}

void setNativeProgramCounter(void* context, std::uintptr_t programCounter) noexcept
{
    static_cast<ucontext_t*>(context)->uc_mcontext.gregs[REG_RIP] = static_cast<greg_t>(programCounter);
}

std::uintptr_t nativeGeneralRegister(void const* context, uint8_t number) noexcept
{
    return registerOf(blockOf(context), RegisterSlotTable, number);
}

} // namespace isoline::platform
