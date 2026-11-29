// SPDX-License-Identifier: Apache-2.0
// Linux arm64: ucontext_t::uc_mcontext, x0 … x30 in regs, then sp and pc.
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
    /// x0 … x30, then sp.
    constexpr auto RegisterSlotTable = std::to_array<RegisterSlotRow>({
        { .number = 0, .offset = offsetof(mcontext_t, regs) + (0 * sizeof(uint64_t)) },
        { .number = 1, .offset = offsetof(mcontext_t, regs) + (1 * sizeof(uint64_t)) },
        { .number = 2, .offset = offsetof(mcontext_t, regs) + (2 * sizeof(uint64_t)) },
        { .number = 3, .offset = offsetof(mcontext_t, regs) + (3 * sizeof(uint64_t)) },
        { .number = 4, .offset = offsetof(mcontext_t, regs) + (4 * sizeof(uint64_t)) },
        { .number = 5, .offset = offsetof(mcontext_t, regs) + (5 * sizeof(uint64_t)) },
        { .number = 6, .offset = offsetof(mcontext_t, regs) + (6 * sizeof(uint64_t)) },
        { .number = 7, .offset = offsetof(mcontext_t, regs) + (7 * sizeof(uint64_t)) },
        { .number = 8, .offset = offsetof(mcontext_t, regs) + (8 * sizeof(uint64_t)) },
        { .number = 9, .offset = offsetof(mcontext_t, regs) + (9 * sizeof(uint64_t)) },
        { .number = 10, .offset = offsetof(mcontext_t, regs) + (10 * sizeof(uint64_t)) },
        { .number = 11, .offset = offsetof(mcontext_t, regs) + (11 * sizeof(uint64_t)) },
        { .number = 12, .offset = offsetof(mcontext_t, regs) + (12 * sizeof(uint64_t)) },
        { .number = 13, .offset = offsetof(mcontext_t, regs) + (13 * sizeof(uint64_t)) },
        { .number = 14, .offset = offsetof(mcontext_t, regs) + (14 * sizeof(uint64_t)) },
        { .number = 15, .offset = offsetof(mcontext_t, regs) + (15 * sizeof(uint64_t)) },
        { .number = 16, .offset = offsetof(mcontext_t, regs) + (16 * sizeof(uint64_t)) },
        { .number = 17, .offset = offsetof(mcontext_t, regs) + (17 * sizeof(uint64_t)) },
        { .number = 18, .offset = offsetof(mcontext_t, regs) + (18 * sizeof(uint64_t)) },
        { .number = 19, .offset = offsetof(mcontext_t, regs) + (19 * sizeof(uint64_t)) },
        { .number = 20, .offset = offsetof(mcontext_t, regs) + (20 * sizeof(uint64_t)) },
        { .number = 21, .offset = offsetof(mcontext_t, regs) + (21 * sizeof(uint64_t)) },
        { .number = 22, .offset = offsetof(mcontext_t, regs) + (22 * sizeof(uint64_t)) },
        { .number = 23, .offset = offsetof(mcontext_t, regs) + (23 * sizeof(uint64_t)) },
        { .number = 24, .offset = offsetof(mcontext_t, regs) + (24 * sizeof(uint64_t)) },
        { .number = 25, .offset = offsetof(mcontext_t, regs) + (25 * sizeof(uint64_t)) },
        { .number = 26, .offset = offsetof(mcontext_t, regs) + (26 * sizeof(uint64_t)) },
        { .number = 27, .offset = offsetof(mcontext_t, regs) + (27 * sizeof(uint64_t)) },
        { .number = 28, .offset = offsetof(mcontext_t, regs) + (28 * sizeof(uint64_t)) },
        { .number = 29, .offset = offsetof(mcontext_t, regs) + (29 * sizeof(uint64_t)) },
        { .number = 30, .offset = offsetof(mcontext_t, regs) + (30 * sizeof(uint64_t)) },
        { .number = 31, .offset = offsetof(mcontext_t, sp) },
    });

    /// The register block: uc_mcontext.
    void const* blockOf(void const* context) noexcept
    {
        return &static_cast<ucontext_t const*>(context)->uc_mcontext;
    }
} // namespace

std::span<RegisterSlotRow const> registerSlotRows() noexcept
{
    return RegisterSlotTable;
}

std::uintptr_t nativeProgramCounter(void const* context) noexcept
{
    return registerAt(blockOf(context), offsetof(mcontext_t, pc));
}

void setNativeProgramCounter(void* context, std::uintptr_t programCounter) noexcept
{
    static_cast<ucontext_t*>(context)->uc_mcontext.pc = programCounter;
}

std::uintptr_t nativeGeneralRegister(void const* context, uint8_t number) noexcept
{
    return registerOf(blockOf(context), RegisterSlotTable, number);
}

} // namespace isoline::platform
