// SPDX-License-Identifier: Apache-2.0
// FreeBSD x86-64: ucontext_t::uc_mcontext's mc_* fields.
#include <sys/types.h>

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
    /// RegisterTable's numbers to mcontext_t (rax 0 … r15 15).
    constexpr auto RegisterSlotTable = std::to_array<RegisterSlotRow>({
        { .number = 0, .offset = offsetof(mcontext_t, mc_rax) },
        { .number = 1, .offset = offsetof(mcontext_t, mc_rcx) },
        { .number = 2, .offset = offsetof(mcontext_t, mc_rdx) },
        { .number = 3, .offset = offsetof(mcontext_t, mc_rbx) },
        { .number = 4, .offset = offsetof(mcontext_t, mc_rsp) },
        { .number = 5, .offset = offsetof(mcontext_t, mc_rbp) },
        { .number = 6, .offset = offsetof(mcontext_t, mc_rsi) },
        { .number = 7, .offset = offsetof(mcontext_t, mc_rdi) },
        { .number = 8, .offset = offsetof(mcontext_t, mc_r8) },
        { .number = 9, .offset = offsetof(mcontext_t, mc_r9) },
        { .number = 10, .offset = offsetof(mcontext_t, mc_r10) },
        { .number = 11, .offset = offsetof(mcontext_t, mc_r11) },
        { .number = 12, .offset = offsetof(mcontext_t, mc_r12) },
        { .number = 13, .offset = offsetof(mcontext_t, mc_r13) },
        { .number = 14, .offset = offsetof(mcontext_t, mc_r14) },
        { .number = 15, .offset = offsetof(mcontext_t, mc_r15) },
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
    return registerAt(blockOf(context), offsetof(mcontext_t, mc_rip));
}

void setNativeProgramCounter(void* context, std::uintptr_t programCounter) noexcept
{
    static_cast<ucontext_t*>(context)->uc_mcontext.mc_rip = static_cast<register_t>(programCounter);
}

std::uintptr_t nativeGeneralRegister(void const* context, uint8_t number) noexcept
{
    return registerOf(blockOf(context), RegisterSlotTable, number);
}

} // namespace isoline::platform
